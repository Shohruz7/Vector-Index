"""The two hnswlib builds the sweep compares (ADR 0010): built by the harness itself, so the
"shipped" and "portable" labels are true by construction.

- shipped:  hnswlib's setup.py defaults (-O3 -march=native; -mcpu=apple-m1 on macOS when
            -march=native is unsupported). HNSWLIB_NO_NATIVE is removed from the environment.
- portable: HNSWLIB_NO_NATIVE=1 (-O3 only).

Each lives in bench/.venv-hnswlib-<build> (gitignored), created with `uv venv` and
`uv pip install --no-cache` of the hnswlib and numpy versions pinned in bench/uv.lock. A marker
file records what was installed; a matching marker means the environment is reused.
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
import tomllib
from collections.abc import Callable, Sequence
from pathlib import Path

BENCH = Path(__file__).resolve().parent
BUILDS = ("shipped", "portable")
BUILD_FLAGS = {
    "shipped": "-O3 -march=native (hnswlib setup.py default; -mcpu=apple-m1 on macOS if "
    "-march=native is unsupported)",
    "portable": "-O3 (HNSWLIB_NO_NATIVE=1)",
}
MARKER = "vindex-hnswlib-build.json"

Runner = Callable[[Sequence[str], dict[str, str]], None]


def _default_runner(cmd: Sequence[str], env: dict[str, str]) -> None:
    subprocess.run(list(cmd), env=env, check=True)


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
) -> Path:
    """Creates (or reuses) the environment for `build`; returns its Python interpreter."""
    venv = env_dir(build, root)
    versions = locked_versions(lock)
    want = {
        "build": build,
        "hnswlib": versions["hnswlib"],
        "numpy": versions["numpy"],
        "python": f"{sys.version_info.major}.{sys.version_info.minor}",
    }
    marker = venv / MARKER
    py = python_path(venv)
    if marker.exists() and py.exists():
        try:
            if json.loads(marker.read_text()) == want:
                return py
        except json.JSONDecodeError:
            pass

    env = dict(os.environ)
    env.pop("HNSWLIB_NO_NATIVE", None)
    if build == "portable":
        env["HNSWLIB_NO_NATIVE"] = "1"
    runner(["uv", "venv", "--quiet", "--clear", "--python", want["python"], str(venv)], env)
    runner(
        [
            "uv", "pip", "install", "--quiet", "--no-cache", "--python", str(py),
            f"hnswlib=={want['hnswlib']}", f"numpy=={want['numpy']}",
        ],
        env,
    )  # fmt: skip
    marker.write_text(json.dumps(want, indent=2) + "\n")
    return py


if __name__ == "__main__":  # `uv run python hnswlib_envs.py`: build both up front
    for b in BUILDS:
        print(f"{b}: {ensure(b)}")
