"""infra/scripts/run-bench.sh with fake system commands: what it does when things fail.

The successful path with real tools runs in CI (job cloud-script).
"""

from __future__ import annotations

import json
import os
import pwd
import shutil
import subprocess
from dataclasses import dataclass
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
SCRIPT = REPO / "infra/scripts/run-bench.sh"

# Each fake records its call in $CALLS. FAKE_<NAME>_EXIT makes it fail.
RECORD = 'echo "$(basename "$0") $*" >>"$CALLS"\n'
SIMPLE = ("systemctl", "snap", "cloud-init", "shutdown", "sleep", "curl", "apt-get")
# `uv run ... sweep.py --out-dir D`: exits with the next code of FAKE_SWEEP (0 and 3 write a result).
FAKE_UV = (
    RECORD
    + """
[[ "$1" == run ]] || exit 0
out="${@: -1}"
n=$(grep -c '^uv run' "$CALLS")
code=$(echo "$FAKE_SWEEP" | cut -d, -f"$n")
[[ "$code" == 0 || "$code" == 3 ]] && echo '{}' >"$out/sweep-result.json"
exit "$code"
"""
)
FAKE_RUNUSER = 'shift 3\nexec "$@"\n'  # runuser -u <user> -- cmd...
# timeout [-k 60] <seconds> cmd... (macOS has no timeout)
FAKE_TIMEOUT = RECORD + '[[ "$1" == -k ]] && shift 2\nshift\nexec "$@"\n'


@dataclass
class Machine:
    root: Path
    env: dict[str, str]

    def run(self, **overrides: str) -> tuple[subprocess.CompletedProcess, list[str]]:
        done = subprocess.run(
            ["bash", str(SCRIPT)],
            check=False,
            env={**self.env, **overrides},
            capture_output=True,
            text=True,
            timeout=60,
        )
        return done, (self.root / "calls").read_text().splitlines()

    def uploaded(self, name: str) -> Path:
        return self.root / "s3/bucket/results/run-1/c7i.2xlarge" / name

    def status(self) -> dict:
        return json.loads(self.uploaded("status.json").read_text())


def _executable(path: Path, body: str) -> None:
    path.write_text(f"#!/usr/bin/env bash\n{body}")
    path.chmod(0o755)


@pytest.fixture
def machine(tmp_path: Path) -> Machine:
    fakes = tmp_path / "fakes"
    fakes.mkdir()
    for name in SIMPLE:
        upper = name.upper().replace("-", "_")
        _executable(fakes / name, RECORD + f"exit ${{FAKE_{upper}_EXIT:-0}}\n")
    _executable(fakes / "uv", FAKE_UV)
    _executable(fakes / "runuser", FAKE_RUNUSER)
    _executable(fakes / "timeout", FAKE_TIMEOUT)
    shutil.copy(REPO / "bench/tests/fake_aws.sh", fakes / "aws")

    # A repository with just what the script uses from the real one.
    origin = tmp_path / "origin"
    (origin / "scripts").mkdir(parents=True)
    (origin / "bench").mkdir()
    (origin / "bench/.keep").write_text("")
    _executable(origin / "scripts/fetch_data.sh", 'echo "fetch_data $*" >>"$CALLS"\n')
    git = ["git", "-C", str(origin), "-c", "user.name=t", "-c", "user.email=t@t"]
    for args in (["init", "-q"], ["add", "-A"], ["commit", "-qm", "c"]):
        subprocess.run([*git, *args], check=True)
    commit = subprocess.run(
        [*git, "rev-parse", "HEAD"], check=True, capture_output=True, text=True
    ).stdout.strip()

    datasets = tmp_path / "s3/bucket/datasets"
    datasets.mkdir(parents=True)
    for archive in ("siftsmall.tar.gz", "sift.tar.gz"):
        (datasets / archive).write_text("archive")

    env = {
        "PATH": f"{fakes}{os.pathsep}{os.environ['PATH']}",
        "HOME": str(tmp_path),
        "CALLS": str(tmp_path / "calls"),
        "FAKE_S3": str(tmp_path / "s3"),
        "FAKE_SWEEP": "0",
        "REPO_URL": str(origin),
        "RUN_USER": pwd.getpwuid(os.getuid()).pw_name,
        "WORK_DIR": str(tmp_path / "work"),
        "COMMIT": commit,
        "DATASET": "sift1m",
        "GRID": "sift1m-full",
        "RUN_ID": "run-1",
        "LABEL": "c7i.2xlarge",
        "BUCKET": "bucket",
    }
    return Machine(tmp_path, env)


def sweeps(calls: list[str]) -> list[str]:
    return [c for c in calls if c.startswith("uv run")]


def shutdowns(calls: list[str]) -> list[str]:
    return [c for c in calls if c.startswith("shutdown")]


def test_success_uploads_result_then_status_and_shuts_down(machine: Machine) -> None:
    done, calls = machine.run()
    assert done.returncode == 0, done.stdout + done.stderr
    assert machine.uploaded("sweep-result.json").read_text() == "{}\n"
    assert machine.uploaded("run.log").exists()
    assert machine.status() == {
        "exit_code": 0,
        "commit": machine.env["COMMIT"],
        "label": "c7i.2xlarge",
        "result": "sweep-result.json",
        "kept": False,
    }
    assert shutdowns(calls) == ["shutdown -P +5"]
    assert [c for c in calls if c.startswith("fetch_data")] == [
        "fetch_data siftsmall",
        "fetch_data sift1m",
    ]
    assert "--grid grids/sift1m-full.json --dataset sift1m" in sweeps(calls)[0]


def test_the_extras_run_extras_py_instead_of_a_grid(machine: Machine) -> None:
    done, calls = machine.run(GRID="extras")
    assert done.returncode == 0, done.stdout + done.stderr
    [command] = sweeps(calls)
    assert "python extras.py --dataset sift1m --out-dir" in command
    assert machine.status()["result"] == "sweep-result.json"


def test_a_failed_install_still_reports_and_shuts_down(machine: Machine) -> None:
    done, calls = machine.run(FAKE_APT_GET_EXIT="100")
    assert done.returncode == 100
    assert machine.status()["exit_code"] == 100
    assert machine.status()["result"] is None
    assert not sweeps(calls)
    assert shutdowns(calls) == ["shutdown -P +5"]


@pytest.mark.parametrize(
    ("codes", "runs", "final"),
    [("1,0", 2, 0), ("1,1", 2, 1), ("1,3", 2, 3), ("3", 1, 3), ("4", 1, 4), ("124", 1, 124)],
)
def test_only_a_failed_unit_is_retried_and_only_once(
    machine: Machine, codes: str, runs: int, final: int
) -> None:
    done, calls = machine.run(FAKE_SWEEP=codes)
    assert done.returncode == final
    assert len(sweeps(calls)) == runs
    assert machine.status()["exit_code"] == final
    assert (machine.status()["result"] is None) == (final in (1, 4, 124))


def test_a_result_that_cannot_be_uploaded_keeps_the_machine_up(machine: Machine) -> None:
    done, calls = machine.run(FAKE_AWS_FAIL="sweep-result.json")
    assert machine.status()["result"] is None
    assert machine.status()["kept"] is True
    assert not shutdowns(calls)
    assert (machine.root / "work/out/sweep-result.json").exists()
    assert "stays in" in done.stdout
    assert len([c for c in calls if c.startswith("sleep")]) == 3  # three attempts


def test_the_sweep_is_stopped_half_an_hour_before_the_cap(machine: Machine) -> None:
    _, calls = machine.run(MAX_HOURS="2")
    [limit] = [c for c in calls if c.startswith("timeout -k")]
    uptime = Path("/proc/uptime")
    booted = int(float(uptime.read_text().split()[0])) if uptime.exists() else 0
    left = 2 * 3600 - 1800 - booted
    if left > 0:
        assert left - 120 <= int(limit.split()[3]) <= left + 120


def test_no_time_left_means_no_sweep_but_a_report(machine: Machine) -> None:
    done, calls = machine.run(MAX_HOURS="0")
    assert done.returncode == 124
    assert not sweeps(calls)
    assert machine.status()["exit_code"] == 124


def test_without_parameters_nothing_runs(machine: Machine) -> None:
    done = subprocess.run(
        ["bash", str(SCRIPT)],
        check=False,
        env={k: v for k, v in machine.env.items() if k != "BUCKET"},
        capture_output=True,
        text=True,
    )
    assert done.returncode != 0
    assert "BUCKET" in done.stderr
    assert not (machine.root / "calls").exists()
