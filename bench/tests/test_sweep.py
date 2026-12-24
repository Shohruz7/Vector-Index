from __future__ import annotations

import copy
import json
import sys
from pathlib import Path

import pytest

import analyze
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
    def setup(self) -> None:  # never build anything in a test
        self._add_stage("setup_s", 0.0)

    def command_for(self, unit, dataset, efs, out, ids):  # every library is the fake producer
        return [
            sys.executable, str(FAKE), "--dataset", dataset, "--data-dir", str(self.data_dir),
            "--ef-search", ",".join(map(str, efs)), "--ids-dir", str(ids), "--out", str(out),
            "--m", str(unit.m), "--ef-construction", str(unit.ef_construction),
            "--k", str(self.grid["k"]), "--runs", str(self.grid["runs"]),
            *(["--variant", unit.variant_spec] if unit.variant else []),
        ]  # fmt: skip


def make(tmp_path: Path, data_dir: Path, grid: dict = GRID, **kw) -> FakeSweep:
    return FakeSweep(
        grid, json.dumps(grid).encode(), "siftsmall",
        data_dir=data_dir, work_root=tmp_path / "work", vindex_bench=Path("/nonexistent"),
        cpu=None, build_vindex=False, log=lambda *_: None, **kw,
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
        (lambda g: g["libraries"]["vindex"].__setitem__("variants", []), "non-empty list"),
        (lambda g: g["libraries"]["vindex"].__setitem__("variants", [{}, {}]), "twice"),
        (
            lambda g: g["libraries"]["vindex"].__setitem__("variants", [{"links": "nested"}]),
            "must include the default",
        ),
        (
            lambda g: g["libraries"]["vindex"].__setitem__("variants", [{}, {"links": "tree"}]),
            "not built",
        ),
        (
            lambda g: g["libraries"]["vindex"].__setitem__(
                "variants", [{}, {"links": "nested", "visited": "bitset"}]
            ),
            "not built",
        ),
        (
            lambda g: g["libraries"]["vindex"].__setitem__("variants", [{}, {"colour": "red"}]),
            "keys from",
        ),
        (lambda g: g["libraries"]["hnswlib-portable"].__setitem__("variants", [{}]), "allowed"),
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


VARIANT_GRID = {
    **GRID,
    "builds": {"M": [8], "ef_construction": [50]},
    "libraries": {"vindex": {"variants": [{}, {"links": "nested"}, {"prefetch": "all"}]}},
}


def test_variant_units_and_commands(tmp_path: Path) -> None:
    units = sweep.units_for(VARIANT_GRID, "arm64")
    assert [u.key for u in units] == [
        "vindex-M8-efc50", "vindex[nested]-M8-efc50", "vindex[prefetch-all]-M8-efc50",
        "vindex[default-end]-M8-efc50",  # the default again, to measure drift across variants
    ]  # fmt: skip
    assert units[3].variant_spec == "links=flat,visited=generation,prefetch=off"
    # A single-variant grid (M3) has no closing run.
    assert [u.key for u in sweep.units_for(GRID, "arm64")][:2] == [
        "vindex-M8-efc50", "vindex-M16-efc50",
    ]  # fmt: skip
    assert units[1].variant_spec == "links=nested,visited=generation,prefetch=off"
    s = sweep.Sweep(
        VARIANT_GRID, b"{}", "siftsmall", data_dir=tmp_path, work_root=tmp_path / "w",
        vindex_bench=tmp_path / "vb", cpu=None, build_vindex=False, log=lambda *_: None,
    )  # fmt: skip
    base = s.command_for(units[0], "siftsmall", [16], tmp_path / "o", tmp_path / "i")
    nested = s.command_for(units[1], "siftsmall", [16], tmp_path / "o", tmp_path / "i")
    assert "--variant" not in base  # the default runs exactly as in M3
    assert nested[-2:] == ["--variant", units[1].variant_spec]
    # Every name in VARIANTS round-trips through its spec, as vindex-bench parses it.
    for name, spec in sweep.VARIANTS.items():
        assert sweep.variant_name(spec) == name


def test_variants_with_identical_ids_merge(tiny_siftsmall: Path, tmp_path: Path) -> None:
    s = make(tmp_path, tiny_siftsmall, grid=VARIANT_GRID)
    _, doc = s.run(tmp_path / "out")
    # The default gets no --variant (same command as M3), so the fake reports none for it.
    assert [r.get("variant", {}).get("links") for r in doc["runs"]] == [
        None, "nested", "flat", "flat",
    ]  # fmt: skip
    assert doc["runs"][2]["variant"]["prefetch"] == "all"
    assert [r["sweep_unit"] for r in doc["runs"]][-1] == "vindex[default-end]-M8-efc50"
    assert set(doc["session"]["drift"]["start"]) == {"vindex"}  # drift: the default only
    drift_units = sorted(p.name for p in (s.work / "drift-start").iterdir())
    assert drift_units == ["vindex"]


def test_variant_with_different_ids_fails_the_merge(
    tiny_siftsmall: Path, tmp_path: Path, monkeypatch
) -> None:
    monkeypatch.setenv("FAKE_DIFFER", sweep.Unit("vindex", 8, 50, "prefetch-all").variant_spec)
    s = make(tmp_path, tiny_siftsmall, grid=VARIANT_GRID)
    with pytest.raises(ValueError, match=r"vindex\[prefetch-all\]-M8-efc50: ids at ef64 differ"):
        s.run(tmp_path / "out")


def test_variant_check_needs_every_ef(tiny_siftsmall: Path, tmp_path: Path) -> None:
    """The check walks the grid's ef values, so a missing ids file can't pass vacuously (the
    merge would also fail earlier, loading the unit's own ids)."""
    s = make(tmp_path, tiny_siftsmall, grid=VARIANT_GRID)
    s.run(tmp_path / "out")
    units = sweep.units_for(VARIANT_GRID, "arm64")
    s.check_variants_agree(units)  # all present and identical
    (s.work / "units" / units[0].key / "ids" / "ids_ef64.npy").unlink()  # the default's
    with pytest.raises(ValueError, match=r"ids_ef64.npy is missing"):
        s.check_variants_agree(units)
    with pytest.raises(ValueError, match="no default-variant unit"):
        s.check_variants_agree(units[1:])


@pytest.mark.parametrize(
    "reported", [None, {"links": "flat", "visited": "generation", "prefetch": "off"}]
)
def test_variant_run_must_report_its_variant(
    tiny_siftsmall: Path, tmp_path: Path, reported
) -> None:
    s = make(tmp_path, tiny_siftsmall, grid=VARIANT_GRID)
    nested = sweep.Unit("vindex", 8, 50, "nested")
    where = s.work / "units" / nested.key
    s.run_unit(nested, "siftsmall", VARIANT_GRID["ef_search"], where)
    doc = json.loads((where / "unit.json").read_text())
    if reported is None:
        doc.pop("variant")
    else:
        doc["variant"] = reported
    (where / "unit.json").write_text(json.dumps(doc))
    with pytest.raises(ValueError, match=r"vindex\[nested\]-M8-efc50: the run reports variant"):
        s.run(tmp_path / "out")


def test_drift_at_9_percent_passes_and_11_percent_is_flagged() -> None:
    ok = sweep.drift_summary({"a": 100.0, "b": 50.0}, {"a": 109.0, "b": 50.0}, 0.10)
    bad = sweep.drift_summary({"a": 100.0, "b": 50.0}, {"a": 100.0, "b": 55.5}, 0.10)
    assert not ok["flagged"] and ok["max_change"] == pytest.approx(0.09)
    assert bad["flagged"] and bad["max_change"] == pytest.approx(0.11)
    # Symmetric: the same 11% slowdown is flagged too.
    slow = sweep.drift_summary({"a": 111.0}, {"a": 100.0}, 0.10)
    assert slow["flagged"] and slow["max_change"] == pytest.approx(0.11)
    with pytest.raises(ValueError):
        sweep.drift_summary({"a": 1.0}, {"b": 1.0}, 0.1)


def test_session_id_depends_on_dataset_and_grid_only() -> None:
    a = sweep.session_id("siftsmall", b"{}")
    assert a == sweep.session_id("siftsmall", b"{}")
    assert a != sweep.session_id("sift1m", b"{}")
    assert a != sweep.session_id("siftsmall", b"{ }")


# ---- end to end with fake producers ----


def test_end_to_end_merge_and_resume(tiny_siftsmall: Path, tmp_path: Path, monkeypatch) -> None:
    # GRID limits portable hnswlib to one config on arm64 only; pin the arch so the expected
    # run list is the same on x86 CI runners.
    monkeypatch.setattr(sweep, "arch", lambda: "arm64")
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
    stages = (
        "load_data_s",
        "setup_s",
        "drift_start_s",
        "units_s",
        "drift_end_s",
        "merge_s",
        "total_s",
    )
    for stage in stages:
        assert stage in ses["stages"]
    assert ses["stages"]["units_s"] > 0  # summed from the per-unit elapsed files
    assert len(ses["hosts"]) == 1 and ses["vindex_bench_built_by_sweep"] is False
    assert doc["host"]["pinning"]

    # A finished session is never silently reused (ADR 0010: a flagged one is remeasured).
    with pytest.raises(sweep.GridError, match="already finished"):
        make(tmp_path, tiny_siftsmall)
    path2, _ = make(tmp_path, tiny_siftsmall, fresh=True).run(tmp_path / "out")
    assert path2 != path and path2.name.endswith("-r2.json")  # never overwrites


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
    _, doc = s.run(tmp_path / "out")
    assert any("skip vindex-M8-efc50" in line for line in logs)
    ses = doc["session"]
    assert len(ses["resumes"]) == 1 and len(ses["hosts"]) == 2  # one host block per invocation
    # The failed invocation's units still count in units_s.
    assert ses["stages"]["units_s"] >= sum(
        float(f.read_text()) for f in (s.work / "units").glob("*/elapsed_s")
    )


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


def test_tie_aware_below_id_recall_is_a_bug(
    tiny_siftsmall: Path, tmp_path: Path, monkeypatch
) -> None:
    monkeypatch.setattr(sweep.recall, "tie_aware_recall", lambda *a, **kw: 0.5)
    with pytest.raises(ValueError, match="tie-aware recall 0.5 is below id recall"):
        make(tmp_path, tiny_siftsmall).run(tmp_path / "out")


def test_setup_builds_vindex_and_hnswlib_before_measuring(tmp_path: Path, monkeypatch) -> None:
    s = sweep.Sweep(
        GRID, b"{}", "siftsmall", data_dir=tmp_path, work_root=tmp_path / "w",
        vindex_bench=tmp_path / "vb", cpu=None, log=lambda *_: None,
    )  # fmt: skip
    calls: list = []  # patched after construction: __init__ runs git for the env block
    monkeypatch.setattr(sweep.subprocess, "run", lambda cmd, **kw: calls.append(cmd))
    monkeypatch.setattr(sweep.hnswlib_envs, "ensure", lambda build: calls.append(("env", build)))
    s.setup()
    assert ["cmake", "--build", "--preset", "release", "--target", "vindex-bench"] in calls
    assert ("env", "portable") in calls


def test_custom_binary_is_not_built_and_must_exist(tmp_path: Path) -> None:
    s = sweep.Sweep(
        {**GRID, "libraries": {"vindex": {}}}, b"{}", "siftsmall", data_dir=tmp_path,
        work_root=tmp_path / "w", vindex_bench=tmp_path / "missing", cpu=None,
        build_vindex=False, log=lambda *_: None,
    )  # fmt: skip
    with pytest.raises(RuntimeError, match="not found"):
        s.setup()


def test_real_command_lines_parse(tmp_path: Path) -> None:
    """The real argv (not the fake producer's) is accepted by the producer's own parser."""
    import producer

    grid = {**GRID, "min_sample_seconds": 0.00001, "spread": {"threshold": 0.1, "max_reruns": 2}}
    s = sweep.Sweep(
        grid, b"{}", "siftsmall", data_dir=tmp_path, work_root=tmp_path / "w",
        vindex_bench=tmp_path / "vb", cpu=None, build_vindex=False, log=lambda *_: None,
    )  # fmt: skip
    cmd = s.command_for(
        sweep.Unit("faiss", 16, 200), "siftsmall", [16, 64], tmp_path / "o", tmp_path / "i"
    )
    assert "1e-05" not in cmd and cmd[cmd.index("--min-sample-seconds") + 1] == "0.000010"
    args = producer.parse_args(cmd[2:])
    assert args.min_sample_seconds == pytest.approx(0.00001) and tuple(args.ef_search) == (16, 64)


def test_linux_without_taskset_refuses_unless_no_pin(tmp_path: Path, monkeypatch) -> None:
    monkeypatch.setattr(sweep.sys, "platform", "linux")
    monkeypatch.setattr(sweep.shutil, "which", lambda _: None)
    kw = {"data_dir": tmp_path, "work_root": tmp_path / "w", "vindex_bench": tmp_path / "vb",
          "cpu": 1, "build_vindex": False, "log": lambda *_: None}  # fmt: skip
    with pytest.raises(sweep.GridError, match="taskset not found"):
        sweep.Sweep(GRID, b"{}", "siftsmall", **kw)
    assert sweep.Sweep(GRID, b"{}", "siftsmall", no_pin=True, **kw).taskset == []


def test_merge_failure_is_not_resumable(tmp_path: Path, monkeypatch) -> None:
    grid = tmp_path / "g.json"
    grid.write_text(json.dumps(GRID))

    def boom(self, out_dir):
        raise ValueError("ids disagree")

    monkeypatch.setattr(sweep.Sweep, "run", boom)
    rc = sweep.main(["--grid", str(grid), "--dataset", "siftsmall", "--vindex-bench", "/bin/sh",
                     "--work-root", str(tmp_path / "w"), "--out-dir", str(tmp_path / "o")])  # fmt: skip
    assert rc == sweep.EXIT_NOT_RESUMABLE


ROUNDS_GRID = {**VARIANT_GRID, "rounds": 3}


def test_rounds_alternate_order_and_skip_the_closing_default() -> None:
    keys = [u.key for u in sweep.units_for(ROUNDS_GRID, "arm64")]
    assert keys == [
        "vindex-M8-efc50", "vindex[nested]-M8-efc50", "vindex[prefetch-all]-M8-efc50",
        "vindex[prefetch-all]-M8-efc50-round2", "vindex[nested]-M8-efc50-round2",
        "vindex-M8-efc50-round2",
        "vindex-M8-efc50-round3", "vindex[nested]-M8-efc50-round3",
        "vindex[prefetch-all]-M8-efc50-round3",
    ]  # fmt: skip
    with pytest.raises(sweep.GridError, match="only for an ablation"):
        sweep.validate_grid({**GRID, "rounds": 2})
    with pytest.raises(sweep.GridError, match="rounds"):
        sweep.validate_grid({**ROUNDS_GRID, "rounds": 0})


def test_rounds_session_merges_and_checks_every_round(
    tiny_siftsmall: Path, tmp_path: Path, monkeypatch
) -> None:
    s = make(tmp_path, tiny_siftsmall, grid=ROUNDS_GRID)
    _, doc = s.run(tmp_path / "out")
    assert sorted({r["sweep_round"] for r in doc["runs"]}) == [1, 2, 3]
    # A later round of the default that returns different ids fails the merge too.
    monkeypatch.setenv("FAKE_DIFFER", sweep.Unit("vindex", 8, 50, "nested").variant_spec)
    bad = make(tmp_path / "b", tiny_siftsmall, grid=ROUNDS_GRID)
    with pytest.raises(ValueError, match=r"vindex\[nested\]-M8-efc50: ids at ef64 differ"):
        bad.run(tmp_path / "out2")


KERNEL_GRID = {
    **GRID,
    "libraries": {"vindex": {"variants": [{}, {"kernel": "scalar"}, {"kernel": "avx2"}]}},
}


@pytest.fixture
def x86(monkeypatch):
    monkeypatch.setattr(sweep, "arch", lambda: "x86_64")


def test_avx2_variant_is_skipped_on_arm() -> None:
    names = lambda arch: {u.variant for u in sweep.units_for(KERNEL_GRID, arch)}
    assert names("x86_64") - names("arm64") == {"avx2"}


def test_kernel_variants_set_the_kernel_for_their_units_only(
    tiny_siftsmall: Path, tmp_path: Path, monkeypatch, x86
) -> None:
    monkeypatch.setenv("VINDEX_FORCE_SCALAR", "1")  # stray settings must not reach the default
    monkeypatch.setenv("VINDEX_KERNEL", "scalar")
    s = make(tmp_path, tiny_siftsmall, KERNEL_GRID)
    _, doc = s.run(tmp_path / "out")
    vindex = [(r["sweep_unit"].split("]")[0], r["distance_kernel"]) for r in doc["runs"]]
    assert {k for u, k in vindex if u == "vindex[scalar"} == {"scalar"}
    assert {k for u, k in vindex if u == "vindex[avx2"} == {"avx2"}
    assert {k for u, k in vindex if u not in ("vindex[scalar", "vindex[avx2")} == {"avx512"}
    assert {"scalar", "avx2"} <= {analyze.variant_name(r) for r in doc["runs"]}


def test_scalar_variant_must_report_the_scalar_kernel(
    tiny_siftsmall: Path, tmp_path: Path, monkeypatch
) -> None:
    monkeypatch.setenv("FAKE_KERNEL", "neon")
    s = make(tmp_path, tiny_siftsmall, KERNEL_GRID)
    with pytest.raises(ValueError, match="reports kernel neon, expected scalar"):
        s.run(tmp_path / "out")


@pytest.mark.parametrize("kernel", ["scalar", "avx2"])
def test_default_on_a_compared_kernel_is_no_comparison(
    tiny_siftsmall: Path, tmp_path: Path, monkeypatch, x86, kernel: str
) -> None:
    monkeypatch.setenv("FAKE_KERNEL", kernel)
    s = make(tmp_path, tiny_siftsmall, KERNEL_GRID)
    with pytest.raises(ValueError, match=f"the {kernel} variant has nothing to compare with"):
        s.run(tmp_path / "out")


def test_scalar_variant_is_rejected_on_real_valued_data(tmp_path: Path, capsys) -> None:
    grid = tmp_path / "g.json"
    grid.write_text(json.dumps(KERNEL_GRID))
    args = ["--grid", str(grid), "--dataset", "glove100", "--out-dir", str(tmp_path)]
    assert sweep.main(args) == sweep.EXIT_BAD_ARGS
    assert "integer data" in capsys.readouterr().err
