"""bench/extras.py with a fake vindex-bench: the steps it runs, the file it writes, failures."""

from __future__ import annotations

import json
import sys
from pathlib import Path

import pytest
import test_schema

import extras
import schema

# Records its arguments and writes a valid run with the build threads it was given.
FAKE = """#!{python}
import json, os, sys
args = sys.argv[1:]
opt = lambda flag, default=None: args[args.index(flag) + 1] if flag in args else default
with open({calls!r}, "a") as f:
    f.write(" ".join(args) + "\\n")
threads = opt("--build-threads", "1")
if os.environ.get("FAKE_FAIL") == threads:
    sys.exit(7)
doc = json.loads({int8!r} if opt("--quant") else {run!r})
doc["config"]["build_threads"] = int(threads)
doc["build_seconds"] = 80.0 / int(threads)
open(opt("--out"), "w").write(json.dumps(doc))
"""


@pytest.fixture
def run(tmp_path: Path):
    binary, calls = tmp_path / "vindex-bench", tmp_path / "calls"
    binary.write_text(
        FAKE.format(
            python=sys.executable,
            calls=str(calls),
            int8=json.dumps(test_schema.int8_run()),
            run=json.dumps(test_schema.VALID_RUN),
        )
    )
    binary.chmod(0o755)

    def go() -> tuple[int, list[str], list[Path]]:
        code = extras.main(["--dataset", "siftsmall", "--vindex-bench", str(binary),
                            "--cpu", "0", "--out-dir", str(tmp_path / "out"),
                            "--work-root", str(tmp_path / "work")])  # fmt: skip
        out = tmp_path / "out"
        return code, calls.read_text().splitlines(), sorted(out.glob("*")) if out.exists() else []

    return go


def test_one_file_with_int8_first_and_the_one_thread_build_last(run, capsys) -> None:
    code, calls, files = run()
    assert code == 0
    assert "--quant int8 --rerank-k 0,20,50,100" in calls[0]
    assert [c.split("--build-threads ")[1].split()[0] for c in calls[1:]] == ["2", "4", "8", "1"]
    [path] = files
    assert path.name.startswith("extras-siftsmall-")
    doc = json.loads(path.read_text())
    schema.validate(doc)
    assert [r["config"]["build_threads"] for r in doc["runs"]] == [1, 2, 4, 8, 1]
    assert "8 threads: 10.0 s, 8.00x" in capsys.readouterr().out


def test_a_failed_step_writes_no_results_file(run, monkeypatch, capsys) -> None:
    monkeypatch.setenv("FAKE_FAIL", "4")
    code, calls, files = run()
    assert code == 1
    assert len(calls) == 3 and not files
    assert "build-4 failed (exit 7)" in capsys.readouterr().err


def test_only_the_int8_step_is_pinned() -> None:
    pin = ["taskset", "-c", "1"]
    assert [prefix for _, prefix, _ in extras.steps(pin)] == [pin, [], [], [], []]
