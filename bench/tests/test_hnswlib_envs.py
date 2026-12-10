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
    """Records commands; makes the interpreter path exist the way `uv venv` would."""

    def __init__(self) -> None:
        self.calls: list[tuple[list[str], dict[str, str]]] = []

    def __call__(self, cmd, env) -> None:
        self.calls.append((list(cmd), dict(env)))
        if cmd[:2] == ["uv", "venv"]:
            py = hnswlib_envs.python_path(Path(cmd[-1]))
            py.parent.mkdir(parents=True, exist_ok=True)
            py.write_text("")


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
    assert "--no-cache" in install
    assert "hnswlib==0.8.0" in install and "numpy==2.5.5" in install


def test_matching_marker_reuses_the_environment(tmp_path, lock) -> None:
    uv = FakeUv()
    py = hnswlib_envs.ensure("portable", root=tmp_path, lock=lock, runner=uv)
    assert hnswlib_envs.ensure("portable", root=tmp_path, lock=lock, runner=uv) == py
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
