"""The two hnswlib builds the sweep compares (ADR 0010): built by the harness itself, so the
"shipped" and "portable" labels are true by construction.

- shipped:  hnswlib's setup.py defaults (-O3 plus -march=native when the compiler accepts it;
            on macOS -mcpu=apple-m1 if it doesn't). HNSWLIB_NO_NATIVE is removed.
- portable: HNSWLIB_NO_NATIVE=1 (-O3 only).

Each lives in bench/.venv-hnswlib-<build> (gitignored), created with `uv venv` and
`uv pip install -v --no-cache --no-binary hnswlib` of the versions pinned in bench/uv.lock, so
it is always compiled here, never taken from a wheel. The recorded flags are read from
setup.py's own lines in that build log, not assumed. A marker file records what was built and
on which machine; only a matching marker is reused.
"""

from __future__ import annotations

import json
import os
import platform
import subprocess
import sys
import tomllib
from collections.abc import Callable, Sequence
from dataclasses import dataclass
from pathlib import Path

import envinfo

BENCH = Path(__file__).resolve().parent
BUILDS = ("shipped", "portable")
MARKER = "vindex-hnswlib-build.json"

Runner = Callable[[Sequence[str], dict[str, str]], str]


@dataclass(frozen=True)
class Env:
    python: Path
    flags: str  # what setup.py says it compiled with


def _default_runner(cmd: Sequence[str], env: dict[str, str]) -> str:
    done = subprocess.run(list(cmd), env=env, check=True, capture_output=True, text=True)
    return done.stdout + done.stderr


def observed_flags(build: str, log: str) -> str:
    """The native flag hnswlib 0.8.0's setup.py reports in its build log (it prints one line
    per decision). Raises when a "shipped" log has none of them: the flags are then unknown."""
    if build == "portable":
        return "-O3 (HNSWLIB_NO_NATIVE=1)"
    if "flag: -march=native is available" in log:
        return "-O3 -march=native"
    if "adding flag: -mcpu=apple-m1" in log:
        return "-O3 -mcpu=apple-m1 (-march=native unsupported)"
    if "removing unsupported compiler flag: -march=native" in log:
        return "-O3 (-march=native unsupported, no fallback)"
    raise RuntimeError(
        "hnswlib build log has no native-flag lines: the shipped build's flags are unknown"
    )


def locked_versions(lock: Path = BENCH / "uv.lock") -> dict[str, str]:
    """hnswlib and numpy versions from uv.lock."""
    packages = tomllib.loads(lock.read_text()).get("package", [])
    found = {p["name"]: p["version"] for p in packages if p.get("name") in ("hnswlib", "numpy")}
    missing = {"hnswlib", "numpy"} - found.keys()
    if missing:
        raise RuntimeError(f"{lock}: no locked version for {sorted(missing)}")
    return found


def env_dir(build: str, root: Path = BENCH) -> Path:
    if build not in BUILDS:
        raise ValueError(f"unknown hnswlib build '{build}' (expected {BUILDS})")
    return root / f".venv-hnswlib-{build}"


def python_path(venv: Path) -> Path:
    return venv / ("Scripts/python.exe" if sys.platform == "win32" else "bin/python")


def ensure(
    build: str,
    *,
    root: Path = BENCH,
    lock: Path = BENCH / "uv.lock",
    runner: Runner = _default_runner,
) -> Env:
    """Creates (or reuses) the environment for `build`."""
    venv = env_dir(build, root)
    versions = locked_versions(lock)
    want = {
        "build": build,
        "hnswlib": versions["hnswlib"],
        "numpy": versions["numpy"],
        "python": f"{sys.version_info.major}.{sys.version_info.minor}",
        # A -march=native build is only valid on the CPU it was compiled for.
        "machine": platform.machine(),
        "cpu_model": envinfo.cpu_model(),
    }
    marker = venv / MARKER
    py = python_path(venv)
    if marker.exists() and py.exists():
        try:
            have = json.loads(marker.read_text())
            if {key: have.get(key) for key in want} == want and have.get("flags"):
                return Env(py, have["flags"])
        except json.JSONDecodeError:
            pass

    env = dict(os.environ)
    env.pop("HNSWLIB_NO_NATIVE", None)
    if build == "portable":
        env["HNSWLIB_NO_NATIVE"] = "1"
    runner(["uv", "venv", "--quiet", "--clear", "--python", want["python"], str(venv)], env)
    log = runner(
        [
            "uv", "pip", "install", "-v", "--no-cache", "--no-binary", "hnswlib",
            "--python", str(py), f"hnswlib=={want['hnswlib']}", f"numpy=={want['numpy']}",
        ],
        env,
    )  # fmt: skip
    flags = observed_flags(build, log)
    marker.write_text(json.dumps({**want, "flags": flags}, indent=2) + "\n")
    return Env(py, flags)


if __name__ == "__main__":  # `uv run python hnswlib_envs.py`: build both up front
    for b in BUILDS:
        e = ensure(b)
        print(f"{b}: {e.python} ({e.flags})")
