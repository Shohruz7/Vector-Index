"""Environment metadata for results files (CONVENTIONS: benchmark rule 2).

Same core keys as the C++ side (tools/bench_env.cpp). Unknown values are "unknown", never
guessed. The hostname is deliberately not recorded.
"""

from __future__ import annotations

import os
import platform
import re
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


def default_kernel_env() -> dict[str, str]:
    """os.environ without the settings that pick a distance kernel (ADR 0002)."""
    settings = ("VINDEX_FORCE_SCALAR", "VINDEX_KERNEL")
    return {k: v for k, v in os.environ.items() if k not in settings}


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


# ---- host metadata for sweep sessions (schema v2 "host"; ADR 0010) ----

IMDS_URL = "http://169.254.169.254"


def cloud_metadata(base_url: str = IMDS_URL, timeout: float = 1.0) -> dict | None:
    """AWS instance identity via IMDSv2 (token, then metadata), or None off EC2 / on any failure.

    Only the instance type, region, availability zone and AMI are read: enough to say where a
    result was measured, nothing that identifies the account or the instance.
    """
    import urllib.error
    import urllib.request

    try:
        token_req = urllib.request.Request(
            f"{base_url}/latest/api/token",
            method="PUT",
            headers={"X-aws-ec2-metadata-token-ttl-seconds": "60"},
        )
        with urllib.request.urlopen(token_req, timeout=timeout) as r:
            token = r.read().decode()

        def get(path: str) -> str:
            req = urllib.request.Request(
                f"{base_url}/latest/meta-data/{path}",
                headers={"X-aws-ec2-metadata-token": token},
            )
            with urllib.request.urlopen(req, timeout=timeout) as r:
                return r.read().decode().strip()

        return {
            "provider": "aws",
            "instance_type": get("instance-type"),
            "region": get("placement/region"),
            "availability_zone": get("placement/availability-zone"),
            "ami_id": get("ami-id"),
        }
    except (urllib.error.URLError, OSError, ValueError):
        return None


def _read(path: Path) -> str | None:
    try:
        return path.read_text().strip()
    except OSError:
        return None


def _governor(sys_root: Path, cpu: int) -> str:
    base = sys_root / "sys/devices/system/cpu"
    for c in (cpu, 0):
        v = _read(base / f"cpu{c}/cpufreq/scaling_governor")
        if v:
            return v
    return "unknown"


def _turbo(sys_root: Path) -> str:
    base = sys_root / "sys/devices/system/cpu"
    no_turbo = _read(base / "intel_pstate/no_turbo")
    if no_turbo in ("0", "1"):
        return "off" if no_turbo == "1" else "on"
    boost = _read(base / "cpufreq/boost")
    if boost in ("0", "1"):
        return "on" if boost == "1" else "off"
    return "unknown"


def _smt(sys_root: Path) -> str:
    active = _read(sys_root / "sys/devices/system/cpu/smt/active")
    return {"1": "on", "0": "off"}.get(active or "", "unknown")


def thread_siblings(cpu: int, sys_root: Path = Path("/")) -> list[int] | None:
    """Logical CPUs sharing a physical core with `cpu` (itself included), or None if unknown."""
    text = _read(sys_root / f"sys/devices/system/cpu/cpu{cpu}/topology/thread_siblings_list")
    if not text:
        return None
    out: list[int] = []
    for part in text.split(","):
        lo, _, hi = part.partition("-")
        out.extend(range(int(lo), int(hi or lo) + 1))
    return out


def _power(sys_root: Path, pmset: str | None) -> str:
    if sys.platform == "darwin":
        if pmset is None:
            return "unknown"
        if "'AC Power'" in pmset:
            return "ac"
        if "'Battery Power'" in pmset:
            return "battery"
        return "unknown"
    supplies = sys_root / "sys/class/power_supply"
    try:
        entries = sorted(supplies.iterdir())
    except OSError:
        return "unknown"
    mains_online = battery = False
    for e in entries:
        kind = _read(e / "type")
        if kind == "Mains" and _read(e / "online") == "1":
            mains_online = True
        elif kind == "Battery":
            battery = True
    if mains_online:
        return "ac"
    return "battery" if battery else "unknown"


_LOW_POWER_MODE = re.compile(r"^\s*lowpowermode\s+(\d+)\s*$", re.MULTILINE)
# Macs with a High Power Mode report "powermode N" instead (0 automatic, 1 low, 2 high).
_POWER_MODE = re.compile(r"^\s*powermode\s+(\d+)\s*$", re.MULTILINE)


def low_power_mode(pmset_settings: str | None) -> bool | None:
    """macOS Low Power Mode from `pmset -g` (the settings in force now): True or False, or None
    when it can't be read. It caps CPU speed, so a session with it on is not citable (ADR 0010).
    """
    if pmset_settings is None:
        return None
    if m := _LOW_POWER_MODE.search(pmset_settings):
        return m.group(1) != "0"
    if m := _POWER_MODE.search(pmset_settings):
        return m.group(1) == "1"
    return None


def host_info(
    pinning: str,
    *,
    cpu: int = 0,
    sys_root: Path = Path("/"),
    imds_url: str | None = IMDS_URL,
    pmset_output: str | None = None,
    pmset_settings: str | None = None,
) -> dict:
    """The session's "host" block. Values that can't be read are "unknown" (cloud: None;
    low_power_mode: None, which is also its value on Linux).

    IMDS is only tried on Linux (EC2); pass imds_url=None to skip it. `pmset_output` is
    `pmset -g batt` (power source), `pmset_settings` is `pmset -g` (Low Power Mode); on macOS
    each is read when not given.
    """
    on_linux = sys.platform.startswith("linux")
    on_mac = sys.platform == "darwin"
    if on_mac and pmset_output is None:
        pmset_output = _run("pmset", "-g", "batt")
    if on_mac and pmset_settings is None:
        pmset_settings = _run("pmset", "-g")
    return {
        "cloud": cloud_metadata(imds_url) if (imds_url and on_linux) else None,
        "kernel": platform.release() or "unknown",
        "governor": _governor(sys_root, cpu) if on_linux else "unknown",
        "turbo": _turbo(sys_root) if on_linux else "unknown",
        "smt": _smt(sys_root) if on_linux else "unknown",
        "power": _power(sys_root, pmset_output),
        "low_power_mode": low_power_mode(pmset_settings) if on_mac else None,
        "pinning": pinning,
    }
