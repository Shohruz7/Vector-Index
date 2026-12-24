"""bench/extras.py with a fake vindex-bench: the steps it runs, the file it writes, failures."""

from __future__ import annotations

import json
import sys
from dataclasses import dataclass
from pathlib import Path

import pytest
import test_schema

import envinfo
import extras
import schema

# Records its arguments and kernel settings, and writes a valid run with perfect ids.
FAKE = """#!{python}
import json, os, sys
from pathlib import Path
sys.path.insert(0, {bench!r})
import numpy as np
import datasets, envinfo
args = sys.argv[1:]
opt = lambda flag, default=None: args[args.index(flag) + 1] if flag in args else default
settings = [k for k in ("VINDEX_FORCE_SCALAR", "VINDEX_KERNEL") if k in os.environ]
with open({calls!r}, "a") as f:
    f.write(" ".join(args + settings) + "\\n")
threads = opt("--build-threads", "1")
if os.environ.get("FAKE_FAIL") == threads:
    sys.exit(7)
doc = json.loads({int8!r} if opt("--quant") else {run!r})
doc["env"] |= {{k: v for k, v in envinfo.collect_env(()).items() if k.startswith("git_")}}
doc["config"]["build_threads"] = int(threads)
doc["build_seconds"] = 80.0 / int(threads)
[point] = doc["points"]
point["recall_at_k"] = float(os.environ.get("FAKE_RECALL", "1.0"))
point["recall_at_k_tie_aware"] = None
if "drift-end" in opt("--out"):
    point["qps"]["median"] *= float(os.environ.get("FAKE_DRIFT", "1.0"))
params, ds = point["params"], datasets.load("siftsmall", Path(opt("--data-dir")))
prefix = f"int8-rr{{params['rerank_k']}}_" if "quant" in params else ""
name = f"ids_{{prefix}}ef{{params['ef_search']}}.npy"
np.save(Path(opt("--ids-dir")) / name, ds.groundtruth[:, :10].astype(np.uint64))
open(opt("--out"), "w").write(json.dumps(doc))
"""


@dataclass
class Harness:
    root: Path

    def run(self, *extra: str) -> int:
        return extras.main([
            "--dataset", "siftsmall", "--vindex-bench", str(self.root / "vindex-bench"),
            "--data-dir", str(self.root / "data"), "--cpu", "0",
            "--out-dir", str(self.root / "out"), "--work-root", str(self.root / "work"), *extra,
        ])  # fmt: skip

    def calls(self) -> list[str]:
        path = self.root / "calls"
        return path.read_text().splitlines() if path.exists() else []

    def results(self) -> list[Path]:
        return sorted((self.root / "out").glob("*"))


@pytest.fixture
def h(tiny_siftsmall: Path, tmp_path: Path) -> Harness:
    binary = tmp_path / "vindex-bench"
    binary.write_text(
        FAKE.format(
            python=sys.executable,
            bench=str(extras.BENCH),
            calls=str(tmp_path / "calls"),
            int8=json.dumps(test_schema.int8_run()),
            run=json.dumps(test_schema.VALID_RUN),
        )
    )
    binary.chmod(0o755)
    return Harness(tmp_path)


def test_one_file_with_every_step_between_two_reference_points(h: Harness, capsys) -> None:
    assert h.run() == 0, capsys.readouterr().err
    calls = h.calls()
    assert len(calls) == 7
    assert "drift-start" in calls[0] and "drift-end" in calls[-1]
    assert "--quant int8 --rerank-k 0,20,50,100" in calls[1]
    assert [c.split("--build-threads ")[1].split()[0] for c in calls[2:-1]] == ["2", "4", "8", "1"]
    [path] = h.results()
    assert path.name.startswith("extras-siftsmall-")
    doc = json.loads(path.read_text())
    schema.validate(doc)
    assert [r["config"]["build_threads"] for r in doc["runs"]] == [1, 2, 4, 8, 1]
    assert {p["recall_at_k_tie_aware"] for r in doc["runs"] for p in r["points"]} == {1.0}
    assert doc["drift"]["flagged"] is False
    assert "8 threads: 10.0 s, 8.00x" in capsys.readouterr().out


def test_drift_is_flagged_but_the_file_is_kept(h: Harness, monkeypatch) -> None:
    monkeypatch.setenv("FAKE_DRIFT", "0.8")
    assert h.run() == 3
    [path] = h.results()
    assert json.loads(path.read_text())["drift"]["flagged"] is True


def test_a_failed_step_writes_no_results_file(h: Harness, monkeypatch, capsys) -> None:
    monkeypatch.setenv("FAKE_FAIL", "4")
    assert h.run() == 1
    assert len(h.calls()) == 4 and not h.results()
    assert "build-4 failed (exit 7)" in capsys.readouterr().err


def test_a_recall_its_ids_do_not_give_is_refused(h: Harness, monkeypatch, capsys) -> None:
    monkeypatch.setenv("FAKE_RECALL", "0.5")
    assert h.run() == 1
    assert not h.results() and "its ids give 1.0" in capsys.readouterr().err


def test_stray_kernel_settings_reach_no_step(h: Harness, monkeypatch) -> None:
    monkeypatch.setenv("VINDEX_FORCE_SCALAR", "1")
    monkeypatch.setenv("VINDEX_KERNEL", "scalar")
    assert not {"VINDEX_FORCE_SCALAR", "VINDEX_KERNEL"} & set(envinfo.default_kernel_env())
    assert h.run() == 0
    assert not [c for c in h.calls() if "VINDEX_" in c]


def test_an_unusable_output_directory_fails_before_measuring(h: Harness) -> None:
    (h.root / "file").write_text("")
    assert h.run("--out-dir", str(h.root / "file")) == 2
    assert not h.calls()


def test_only_the_int8_step_is_pinned() -> None:
    pin = ["taskset", "-c", "1"]
    assert [prefix for _, prefix, _ in extras.steps(pin)] == [pin, [], [], [], []]
