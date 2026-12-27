"""infra/scripts/check_server.py, the check of a deployment, against a real server on this machine.
Needs a built vindex-server (VINDEX_SERVER, or build/release) and siftsmall; skipped without."""

from __future__ import annotations

import importlib.util
import json
import os
import shutil
import signal
import subprocess
from pathlib import Path

import pytest

import envinfo
import server

REPO = envinfo.REPO
BINARY = Path(os.environ.get("VINDEX_SERVER", REPO / "build/release/vindex-server"))
DATA = Path(os.environ.get("VINDEX_SIFTSMALL", REPO / "data/siftsmall"))
pytestmark = pytest.mark.skipif(
    not BINARY.exists() or not DATA.exists(), reason="needs vindex-server and siftsmall"
)

spec = importlib.util.spec_from_file_location("check", REPO / "infra/scripts/check_server.py")
check = importlib.util.module_from_spec(spec)
spec.loader.exec_module(check)


class Local(check.Machine):
    """Starts the server itself, in place of systemd and docker; the fake aws keeps the copies."""

    def __init__(self, tmp: Path) -> None:
        self.tmp = tmp
        (tmp / "bin").mkdir()
        (tmp / "s3").mkdir()
        shutil.copy(REPO / "tests/fake_aws_s3.sh", tmp / "bin/aws")
        self.start()

    def start(self) -> None:
        self.server = server.Server(
            BINARY, self.tmp / "data", [], VINDEX_S3_URL="s3://bucket/server",
            FAKE_S3=str(self.tmp / "s3"), PATH=f"{self.tmp}/bin:/usr/bin:/bin",
        )  # fmt: skip
        self.token = self.server.token

    def boot_id(self) -> str:
        return str(self.server.process.pid)

    def port(self) -> int:
        return self.server.port

    def kill(self) -> None:
        self.server.stop(signal.SIGKILL)
        self.after_kill()
        self.start()

    def after_kill(self) -> None:
        pass

    def fetch_copy(self, collection: str, file: str) -> Path:
        source = self.tmp / "s3/bucket/server" / collection / file
        if not source.exists():
            raise RuntimeError("not there yet")
        return Path(shutil.copy(source, self.tmp / "data" / file))

    def restore(self, copy: Path, name: str) -> None:
        self.server.stop()
        environment = {"VINDEX_DATA": str(self.tmp / "data")}
        subprocess.run([BINARY, "restore", copy, name], env=environment, check=True)
        self.start()


@pytest.fixture
def machine(tmp_path: Path, request, monkeypatch):
    monkeypatch.setattr(check, "BOOT_ID", tmp_path / "boot_id")
    m = getattr(request, "param", Local)(tmp_path)
    yield m
    if m.server.process.poll() is None:
        m.server.stop(signal.SIGKILL)


def test_a_good_server_passes_every_check(machine, capsys) -> None:
    check.check_writes(machine, DATA)
    machine.kill()  # as far as the data is concerned, a reboot
    check.check_after_reboot(machine, DATA)
    lines = [json.loads(line) for line in capsys.readouterr().out.splitlines()]
    assert [line["check"] for line in lines] == [
        "write and search", "kill during writes", "snapshot arrives in S3", "restore from S3",
        "reboot",
    ]  # fmt: skip
    assert all(line["passed"] for line in lines) and lines[1]["acknowledged"] > 0


def test_a_machine_that_did_not_restart_is_found(machine, capsys) -> None:
    check.BOOT_ID.write_text(machine.boot_id())
    with pytest.raises(SystemExit):
        check.check_after_reboot(machine, DATA)
    assert "not restarted" in capsys.readouterr().out


class LosesItsLog(Local):
    def after_kill(self) -> None:
        for file in (self.tmp / "data/killed").glob("wal-*"):
            os.truncate(file, file.stat().st_size // 2)


@pytest.mark.parametrize("machine", [LosesItsLog], indirect=True)
def test_lost_writes_are_found(machine, capsys) -> None:
    with pytest.raises(SystemExit):
        check.check_writes(machine, DATA)
    last = json.loads(capsys.readouterr().out.splitlines()[-1])
    assert last["check"] == "kill during writes" and not last["passed"]
