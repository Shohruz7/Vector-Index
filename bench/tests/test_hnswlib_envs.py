from __future__ import annotations

import json
from pathlib import Path

import pytest

import hnswlib_envs

LOCK = """
version = 1
[[package]]
name = "hnswlib"
version = "0.8.0"
[[package]]
name = "numpy"
version = "2.5.5"
"""


class FakeUv:
    """Records commands; makes the interpreter path exist the way `uv venv` would; returns a
    build log like hnswlib 0.8.0's setup.py prints through `uv -v`."""

    def __init__(self, log: str = "DEBUG flag: -march=native is available\n") -> None:
        self.calls: list[tuple[list[str], dict[str, str]]] = []
        self.log = log

    def __call__(self, cmd, env) -> str:
        self.calls.append((list(cmd), dict(env)))
        if cmd[:2] == ["uv", "venv"]:
            py = hnswlib_envs.python_path(Path(cmd[-1]))
            py.parent.mkdir(parents=True, exist_ok=True)
            py.write_text("")
            return ""
        return self.log


@pytest.fixture
def lock(tmp_path: Path) -> Path:
    p = tmp_path / "uv.lock"
    p.write_text(LOCK)
    return p


def test_portable_sets_no_native_and_shipped_removes_it(tmp_path, lock, monkeypatch) -> None:
    monkeypatch.setenv("HNSWLIB_NO_NATIVE", "1")  # as in CI: must not leak into "shipped"
    uv = FakeUv()
    hnswlib_envs.ensure("shipped", root=tmp_path, lock=lock, runner=uv)
    hnswlib_envs.ensure("portable", root=tmp_path, lock=lock, runner=uv)
    shipped_env = uv.calls[1][1]
    portable_env = uv.calls[3][1]
    assert "HNSWLIB_NO_NATIVE" not in shipped_env
    assert portable_env["HNSWLIB_NO_NATIVE"] == "1"
    install = uv.calls[1][0]
    assert "--no-cache" in install and install[install.index("--no-binary") + 1] == "hnswlib"
    assert "hnswlib==0.8.0" in install and "numpy==2.5.5" in install


def test_matching_marker_reuses_the_environment(tmp_path, lock) -> None:
    uv = FakeUv()
    first = hnswlib_envs.ensure("portable", root=tmp_path, lock=lock, runner=uv)
    assert hnswlib_envs.ensure("portable", root=tmp_path, lock=lock, runner=uv) == first
    assert len(uv.calls) == 2  # venv + install, once
    marker = json.loads((tmp_path / ".venv-hnswlib-portable" / hnswlib_envs.MARKER).read_text())
    assert marker["build"] == "portable" and marker["hnswlib"] == "0.8.0"


def test_changed_lock_rebuilds(tmp_path, lock) -> None:
    uv = FakeUv()
    hnswlib_envs.ensure("shipped", root=tmp_path, lock=lock, runner=uv)
    lock.write_text(LOCK.replace("0.8.0", "0.8.1"))
    hnswlib_envs.ensure("shipped", root=tmp_path, lock=lock, runner=uv)
    assert len(uv.calls) == 4


def test_errors(tmp_path) -> None:
    with pytest.raises(ValueError, match="unknown hnswlib build"):
        hnswlib_envs.env_dir("native")
    bad = tmp_path / "uv.lock"
    bad.write_text('version = 1\n[[package]]\nname = "numpy"\nversion = "2"\n')
    with pytest.raises(RuntimeError, match="hnswlib"):
        hnswlib_envs.locked_versions(bad)


def test_real_lock_pins_both() -> None:
    v = hnswlib_envs.locked_versions()
    assert v["hnswlib"] and v["numpy"]


@pytest.mark.parametrize(
    ("log", "flags"),
    [
        ("DEBUG flag: -march=native is available", "-O3 -march=native"),
        (
            "removing unsupported compiler flag: -march=native\nadding flag: -mcpu=apple-m1",
            "-O3 -mcpu=apple-m1 (-march=native unsupported)",
        ),
        (
            "removing unsupported compiler flag: -march=native",
            "-O3 (-march=native unsupported, no fallback)",
        ),
    ],
)
def test_shipped_flags_come_from_the_build_log(tmp_path, lock, log, flags) -> None:
    env = hnswlib_envs.ensure("shipped", root=tmp_path, lock=lock, runner=FakeUv(log))
    assert env.flags == flags
    marker = json.loads((tmp_path / ".venv-hnswlib-shipped" / hnswlib_envs.MARKER).read_text())
    assert marker["flags"] == flags and marker["machine"] and marker["cpu_model"]


def test_shipped_build_without_flag_lines_fails(tmp_path, lock) -> None:
    with pytest.raises(RuntimeError, match="flags are unknown"):
        hnswlib_envs.ensure("shipped", root=tmp_path, lock=lock, runner=FakeUv("no flag lines"))


def test_marker_from_another_cpu_rebuilds(tmp_path, lock) -> None:
    uv = FakeUv()
    hnswlib_envs.ensure("shipped", root=tmp_path, lock=lock, runner=uv)
    marker = tmp_path / ".venv-hnswlib-shipped" / hnswlib_envs.MARKER
    marker.write_text(json.dumps({**json.loads(marker.read_text()), "cpu_model": "Other CPU"}))
    hnswlib_envs.ensure("shipped", root=tmp_path, lock=lock, runner=uv)
    assert len(uv.calls) == 4
