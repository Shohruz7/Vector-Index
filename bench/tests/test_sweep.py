from __future__ import annotations

import copy
import json
import sys
from pathlib import Path

import pytest

import schema
import sweep

FAKE = Path(__file__).resolve().parent / "fake_producer.py"

GRID = {
    "name": "t",
    "k": 10,
    "runs": 2,
    "warmup": 0,
    "ef_search": [16, 64],
    "builds": {"M": [8, 16], "ef_construction": [50]},
    "libraries": {
        "vindex": {},
        "hnswlib-portable": {"configs_by_arch": {"arm64": [{"M": 16, "ef_construction": 50}]}},
    },
    "drift": {
        "dataset": "siftsmall",
        "M": 8,
        "ef_construction": 50,
        "ef_search": 16,
        "threshold": 0.1,
    },
}


class FakeSweep(sweep.Sweep):
    def command_for(self, unit, dataset, efs, out, ids):  # every library is the fake producer
        return [
            sys.executable, str(FAKE), "--dataset", dataset, "--data-dir", str(self.data_dir),
            "--ef-search", ",".join(map(str, efs)), "--ids-dir", str(ids), "--out", str(out),
            "--m", str(unit.m), "--ef-construction", str(unit.ef_construction),
            "--k", str(self.grid["k"]), "--runs", str(self.grid["runs"]),
        ]  # fmt: skip


def make(tmp_path: Path, data_dir: Path, grid: dict = GRID, **kw) -> FakeSweep:
    return FakeSweep(
        grid, json.dumps(grid).encode(), "siftsmall",
        data_dir=data_dir, work_root=tmp_path / "work", vindex_bench=Path("/nonexistent"),
        cpu=None, log=lambda *_: None, **kw,
    )  # fmt: skip


# ---- grid validation ----


@pytest.mark.parametrize(
    ("mutate", "message"),
    [
        (lambda g: g.__setitem__("bogus", 1), "unknown keys"),
        (lambda g: g.pop("drift"), "missing 'drift'"),
        (lambda g: g.__setitem__("ef_search", []), "ef_search"),
        (lambda g: g.__setitem__("ef_search", [16, "x"]), "ef_search"),
        (lambda g: g.__setitem__("ef_search", [5]), ">= k"),
        (lambda g: g["builds"].__setitem__("M", [1]), "builds.M"),
        (lambda g: g["libraries"].__setitem__("annoy", {}), "unknown library"),
        (lambda g: g["libraries"]["vindex"].__setitem__("x", 1), "configs_by_arch"),
        (lambda g: g["drift"].__setitem__("threshold", 0), "drift.threshold"),
        (lambda g: g["drift"].__setitem__("ef_search", 4), "drift.ef_search"),
        (lambda g: g.__setitem__("spread", {"threshold": 0.1, "x": 1}), "spread"),
        (lambda g: g.__setitem__("runs", True), "runs"),
    ],
)
def test_bad_grids_are_rejected(mutate, message: str) -> None:
    g = copy.deepcopy(GRID)
    mutate(g)
    with pytest.raises(sweep.GridError, match=message):
        sweep.validate_grid(g)


def test_committed_grids_are_valid() -> None:
    for path in (Path(sweep.BENCH) / "grids").glob("*.json"):
        sweep.validate_grid(json.loads(path.read_text()))


def test_units_follow_configs_by_arch() -> None:
    arm = [u.key for u in sweep.units_for(GRID, "arm64")]
    x86 = [u.key for u in sweep.units_for(GRID, "x86_64")]
    assert arm == ["vindex-M8-efc50", "vindex-M16-efc50", "hnswlib-portable-M16-efc50"]
    assert x86[-2:] == ["hnswlib-portable-M8-efc50", "hnswlib-portable-M16-efc50"]


def test_drift_at_9_percent_passes_and_11_percent_is_flagged() -> None:
    ok = sweep.drift_summary({"a": 100.0, "b": 50.0}, {"a": 91.0, "b": 50.0}, 0.10)
    bad = sweep.drift_summary({"a": 100.0, "b": 50.0}, {"a": 100.0, "b": 55.5}, 0.10)
    assert not ok["flagged"] and ok["max_change"] == pytest.approx(0.09)
    assert bad["flagged"] and bad["max_change"] == pytest.approx(0.11)
    with pytest.raises(ValueError):
        sweep.drift_summary({"a": 1.0}, {"b": 1.0}, 0.1)


def test_session_id_depends_on_dataset_and_grid_only() -> None:
    a = sweep.session_id("siftsmall", b"{}")
    assert a == sweep.session_id("siftsmall", b"{}")
    assert a != sweep.session_id("sift1m", b"{}")
    assert a != sweep.session_id("siftsmall", b"{ }")


# ---- end to end with fake producers ----


def test_end_to_end_merge_and_resume(tiny_siftsmall: Path, tmp_path: Path) -> None:
    s = make(tmp_path, tiny_siftsmall)
    path, doc = s.run(tmp_path / "out")
    schema.validate(json.loads(path.read_text()))
    assert [r["name"] for r in doc["runs"]] == ["fake-M8", "fake-M16", "fake-M16"]
    for r in doc["runs"]:
        assert all(p["recall_at_k_tie_aware"] == 1.0 for p in r["points"])
        assert "producer_env" in r
    ses = doc["session"]
    assert set(ses["drift"]["start"]) == {"vindex", "hnswlib-portable"}
    assert not ses["drift"]["flagged"] and ses["complete"]
    for stage in ("verify_data_s", "drift_start_s", "units_s", "drift_end_s", "merge_s", "total_s"):
        assert stage in ses["stages"]
    assert doc["host"]["pinning"]

    logs: list[str] = []
    again = make(tmp_path, tiny_siftsmall)
    again.log = logs.append
    path2, doc2 = again.run(tmp_path / "out")
    assert path2 != path and path2.name.endswith("-r2.json")  # never overwrites
    assert sum("skip" in line for line in logs) == 7  # 3 units + 2 x 2 drift
    assert len(doc2["session"]["resumes"]) == 1


def test_resume_on_another_commit_is_refused(tiny_siftsmall: Path, tmp_path: Path) -> None:
    s = make(tmp_path, tiny_siftsmall)
    s._save_state()
    state = json.loads(s.state_path.read_text())
    state["git_commit"] = "0" * 40
    s.state_path.write_text(json.dumps(state))
    with pytest.raises(sweep.GridError, match="--fresh"):
        make(tmp_path, tiny_siftsmall)
    make(tmp_path, tiny_siftsmall, fresh=True)  # --fresh starts over


def test_failed_unit_stops_and_resumes(tiny_siftsmall: Path, tmp_path: Path, monkeypatch) -> None:
    monkeypatch.setenv("FAKE_FAIL", "M16")
    with pytest.raises(RuntimeError, match="vindex-M16-efc50"):
        make(tmp_path, tiny_siftsmall).run(tmp_path / "out")
    monkeypatch.delenv("FAKE_FAIL")
    logs: list[str] = []
    s = make(tmp_path, tiny_siftsmall)
    s.log = logs.append
    s.run(tmp_path / "out")
    assert any("skip vindex-M8-efc50" in line for line in logs)


def test_producer_recall_must_match_its_ids(
    tiny_siftsmall: Path, tmp_path: Path, monkeypatch
) -> None:
    monkeypatch.setenv("FAKE_RECALL", "0.5")  # lies: its ids are perfect
    with pytest.raises(ValueError, match="producer reported recall"):
        make(tmp_path, tiny_siftsmall).run(tmp_path / "out")


def test_main_rejects_bad_grid_and_missing_binary(tmp_path: Path) -> None:
    bad = tmp_path / "g.json"
    bad.write_text("{}")
    assert sweep.main(["--grid", str(bad), "--dataset", "siftsmall"]) == sweep.EXIT_BAD_ARGS
    good = tmp_path / "ok.json"
    good.write_text(json.dumps(GRID))
    rc = sweep.main(["--grid", str(good), "--dataset", "siftsmall", "--vindex-bench", "/nope"])
    assert rc == sweep.EXIT_BAD_ARGS
