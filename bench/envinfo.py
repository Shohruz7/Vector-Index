"""Environment metadata for results files (CONVENTIONS: benchmark rule 2).

Same core keys as the C++ side (tools/bench_env.cpp). Unknown values are "unknown", never
guessed. The hostname is deliberately not recorded.
"""

from __future__ import annotations

import os
import platform
import subprocess
import sys
from datetime import UTC, datetime
from importlib import metadata
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent


def _run(*cmd: str) -> str | None:
    try:
        out = subprocess.run(cmd, capture_output=True, text=True, check=True, timeout=10)
    except (OSError, subprocess.SubprocessError):
        return None
    return out.stdout.strip()


def cpu_model() -> str:
    if sys.platform == "darwin":
        return _run("sysctl", "-n", "machdep.cpu.brand_string") or "unknown"
    try:
        lines = Path("/proc/cpuinfo").read_text().splitlines()
    except OSError:
        return "unknown"
    fields: dict[str, str] = {}
    for line in lines:
        key, _, value = line.partition(":")
        fields.setdefault(key.strip(), value.strip())
    if "model name" in fields:
        return fields["model name"]
    if "CPU implementer" in fields or "CPU part" in fields:
        return (
            f"arm implementer {fields.get('CPU implementer', '')} part {fields.get('CPU part', '')}"
        )
    return "unknown"


def _version(pkg: str) -> str:
    try:
        return metadata.version(pkg)
    except metadata.PackageNotFoundError:
        return "unknown"


def collect_env(packages: tuple[str, ...] = ("numpy", "hnswlib")) -> dict:
    commit = _run("git", "-C", str(REPO), "rev-parse", "HEAD") or "unknown"
    status = _run("git", "-C", str(REPO), "status", "--porcelain", "--untracked-files=no")
    dirty: bool | str = "unknown" if status is None or commit == "unknown" else bool(status)
    return {
        "git_commit": commit,
        "git_dirty": dirty,
        "cpu_model": cpu_model(),
        "arch": platform.machine() or "unknown",
        "os": f"{platform.system()} {platform.release()}",
        "python": platform.python_version(),
        "packages": {p: _version(p) for p in packages},
        "hardware_threads": os.cpu_count(),
        "timestamp_utc": datetime.now(UTC).strftime("%Y-%m-%dT%H:%M:%SZ"),
    }


def short_sha(env: dict) -> str:
    commit = env.get("git_commit", "unknown")
    return commit[:7] if commit != "unknown" else "unknown"


def date_stamp(env: dict) -> str:
    return env["timestamp_utc"][:10].replace("-", "")


def write_results(doc: dict, path: Path) -> Path:
    """Writes doc as JSON; never overwrites (adds -r2, -r3, ...). Returns the path written."""
    import json

    target, n = Path(path), 2
    while target.exists():
        target = path.with_name(f"{path.stem}-r{n}{path.suffix}")
        n += 1
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(json.dumps(doc, indent=2, sort_keys=True) + "\n")
    return target
