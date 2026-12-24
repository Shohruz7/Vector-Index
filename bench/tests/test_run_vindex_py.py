"""run_vindex_py.py writes a valid run with the same recall as vindex-bench at every ef."""

import json
import os
import subprocess
from importlib import util
from pathlib import Path

import pytest

import run_vindex_py
import schema

ROOT = Path(__file__).resolve().parents[2]
BENCH = ROOT / "build" / "release" / "vindex-bench"
EFS = "10,32,128"


def test_recall_matches_vindex_bench(tmp_path):
    # VINDEX_REQUIRE_PY=1 (set in CI) turns a missing prerequisite into a failure.
    needed = {
        "the vindex package (uv run --with ../python)": util.find_spec("vindex"),
        "vindex-bench (make release)": BENCH.exists(),
        "siftsmall (make data)": (ROOT / "data" / "siftsmall").is_dir(),
    }
    missing = [name for name, found in needed.items() if not found]
    if missing:
        message = "missing: " + ", ".join(missing)
        if os.environ.get("VINDEX_REQUIRE_PY") == "1":
            pytest.fail(message)
        pytest.skip(message)

    common = ["--dataset", "siftsmall", "--data-dir", str(ROOT / "data")]
    common += ["--ef-search", EFS, "--runs", "1", "--warmup", "0"]
    subprocess.run(
        [BENCH, "--algorithm", "hnsw", *common, "--out", tmp_path / "cpp.json"],
        check=True,
        capture_output=True,
    )
    assert (
        run_vindex_py.producer.main(
            run_vindex_py.VindexAdapter, "", [*common, "--out", str(tmp_path / "py.json")]
        )
        == 0
    )

    py = json.loads((tmp_path / "py.json").read_text())
    cpp = json.loads((tmp_path / "cpp.json").read_text())
    schema.validate(py)
    assert py["library"]["name"] == "vindex-py"
    assert py["env"]["packages"]["vindex-hnsw"] == py["library"]["version"]
    recalls = [
        {p["params"]["ef_search"]: p["recall_at_k"] for p in run["points"]} for run in (py, cpp)
    ]
    # The two sides average in a different order; one wrong neighbour would change recall by 1e-3.
    assert recalls[0] == pytest.approx(recalls[1], abs=1e-9)
