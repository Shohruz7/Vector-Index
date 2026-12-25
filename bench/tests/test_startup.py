"""bench/startup.py with a fake vindex-bench: the processes it starts, the file it writes, failures."""

from __future__ import annotations

import json
import sys
from pathlib import Path

import pytest
import test_schema

import envinfo
import schema
import startup

# Records its arguments, and writes a run like the real one; --save-index leaves two small files.
FAKE = """#!{python}
import json, os, sys
from pathlib import Path
sys.path.insert(0, {bench!r})
import envinfo
args = sys.argv[1:]
opt = lambda flag: args[args.index(flag) + 1] if flag in args else None
with open({calls!r}, "a") as f:
    f.write(" ".join(args) + "\\n")
file = opt("--open-index")
if os.environ.get("FAKE_FAIL") and os.environ["FAKE_FAIL"] in " ".join(args):
    print("broken", file=sys.stderr)
    sys.exit(7)
doc = json.loads({int8!r} if not file or "int8" in file else {run!r})
doc["env"]["pinning"] = "none"
if os.environ.get("FAKE_OLD_BINARY") is None:
    doc["env"] |= {{k: v for k, v in envinfo.collect_env(()).items() if k.startswith("git_")}}
if file:
    assert Path(file).exists()
    doc["open"] = json.loads({open!r})
    doc["open"]["mode"] = opt("--open-mode")
    doc["points"][0]["recall_at_k"] = 0.5 if os.environ.get("FAKE_RECALL") == opt("--open-mode") else 1.0
else:
    doc["points"][0]["recall_at_k"] = 1.0
    doc["points"] *= 2  # f32, then int8
    doc["saved"] = {{}}
    for name in ("f32", "int8"):
        Path(opt("--save-index"), name + ".vidx").write_text("x")
        doc["saved"][name] = {{"seconds": 0.5, "file_bytes": 1}}
Path(opt("--out")).write_text(json.dumps(doc))
"""


@pytest.fixture
def run(tmp_path: Path, monkeypatch):
    binary = tmp_path / "vindex-bench"
    binary.write_text(
        FAKE.format(
            python=sys.executable,
            bench=str(startup.BENCH),
            calls=str(tmp_path / "calls"),
            int8=json.dumps(test_schema.int8_run()),
            run=json.dumps(test_schema.VALID_RUN),
            open=json.dumps(test_schema.OPEN),
        )
    )
    binary.chmod(0o755)

    def main(*extra: str) -> int:
        return startup.main([
            "--dataset", "siftsmall", "--vindex-bench", str(binary),
            "--out-dir", str(tmp_path / "out"), "--work-root", str(tmp_path / "work"), *extra,
        ])  # fmt: skip

    return main


def calls(tmp_path: Path) -> list[str]:
    return (tmp_path / "calls").read_text().splitlines()


def results(tmp_path: Path) -> list[Path]:
    return sorted((tmp_path / "out").glob("*"))


def test_every_kind_of_start_is_sampled_in_its_own_process(run, tmp_path, capsys) -> None:
    assert run("--warm-only", "--samples", "2") == 0, capsys.readouterr().err
    build, *opens = calls(tmp_path)
    assert "--save-index" in build and "--quant int8" in build
    assert len(opens) == 2 * 2 * 2  # samples x files x modes
    assert not [c for c in opens if "--quant" in c or "--m " in c]
    assert all(("--rerank-k 50" in c) == ("int8.vidx" in c) for c in opens)
    [path] = results(tmp_path)
    assert path.name.startswith("startup-siftsmall-")
    doc = json.loads(path.read_text())
    schema.validate(doc)
    assert {r["open"]["cache"] for r in doc["runs"]} == {"warm"}
    assert list((tmp_path / "work").iterdir()) == []  # the index files are gone
    out = capsys.readouterr().out
    assert "f32: 1 bytes" in out and "int8  mmap  warm" in out


def test_cold_samples_purge_before_each_start(run, tmp_path, monkeypatch) -> None:
    commands = []
    real = startup.subprocess.run

    def fake(cmd, **kwargs):
        if cmd[0] != "sudo":
            return real(cmd, **kwargs)
        commands.append((cmd, len(calls(tmp_path)) if (tmp_path / "calls").exists() else 0))
        return None

    monkeypatch.setattr(startup.subprocess, "run", fake)
    monkeypatch.setattr(startup.sys, "platform", "darwin")
    monkeypatch.setattr(envinfo, "host_info", lambda *a, **k: {})
    monkeypatch.setattr(schema, "validate", lambda doc: None)  # host is faked
    assert run("--samples", "1") == 0
    # The password first, then a purge directly before each of the four cold starts.
    assert commands == [(["sudo", "-v"], 0)] + [(["sudo", "-n", "purge"], n) for n in (1, 2, 3, 4)]
    [path] = results(tmp_path)
    caches = [r["open"]["cache"] for r in json.loads(path.read_text())["runs"]]
    assert caches == ["cold"] * 4 + ["warm"] * 4


def test_warm_samples_read_the_file_before_each_start(run, tmp_path, monkeypatch) -> None:
    read = []
    real = startup.read_file

    def spy(path: Path) -> None:
        real(path)
        read.append((path.name, len(calls(tmp_path))))

    monkeypatch.setattr(startup, "read_file", spy)
    assert run("--warm-only", "--samples", "1") == 0
    assert read == [("f32.vidx", 1), ("f32.vidx", 2), ("int8.vidx", 3), ("int8.vidx", 4)]


def test_a_binary_from_another_commit_is_refused(run, tmp_path, monkeypatch, capsys) -> None:
    monkeypatch.setenv("FAKE_OLD_BINARY", "1")
    assert run("--warm-only") == 1
    assert not results(tmp_path) and "git_commit: differs" in capsys.readouterr().err


def test_a_failed_start_writes_no_results_file(run, tmp_path, monkeypatch, capsys) -> None:
    monkeypatch.setenv("FAKE_FAIL", "--open-mode mmap")
    assert run("--warm-only") == 1
    assert not results(tmp_path)
    assert "f32-mmap-warm-1 failed (exit 7): broken" in capsys.readouterr().err


def test_starts_must_have_the_recall_of_the_build(run, tmp_path, monkeypatch, capsys) -> None:
    monkeypatch.setenv("FAKE_RECALL", "mmap")
    assert run("--warm-only") == 1
    assert not results(tmp_path) and "recall differs" in capsys.readouterr().err


def test_cold_samples_need_macos(run, monkeypatch, capsys) -> None:
    monkeypatch.setattr(startup.sys, "platform", "linux")
    assert run() == 2
    assert "--warm-only" in capsys.readouterr().err
