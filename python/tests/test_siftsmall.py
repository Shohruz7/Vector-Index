"""Python gets the same results as vindex-bench: same machine, parameters and seed."""

import os
import subprocess
from pathlib import Path

import datasets  # bench/datasets.py
import numpy as np
import pytest

import vindex

ROOT = Path(__file__).resolve().parents[2]
BENCH = ROOT / "build" / "release" / "vindex-bench"
BASE_FILE = ROOT / "data" / "siftsmall" / "siftsmall_base.fvecs"
EFS = (10, 32, 128)


def test_same_results_as_vindex_bench(tmp_path):
    for needed, fix in ((BENCH, "make release"), (BASE_FILE, "make data")):
        if not needed.exists():
            message = f"{needed} is missing (run `{fix}`)"
            if os.environ.get("VINDEX_REQUIRE_DATA") == "1":
                pytest.fail(message)
            pytest.skip(message)
    command = [BENCH, "--dataset", "siftsmall", "--data-dir", ROOT / "data"]
    command += ["--algorithm", "hnsw", "--ef-search", ",".join(map(str, EFS))]
    command += ["--runs", "1", "--warmup", "0"]
    command += ["--ids-dir", tmp_path, "--out", tmp_path / "run.json"]
    subprocess.run(command, check=True, capture_output=True)

    data = datasets.load("siftsmall", ROOT / "data")
    # The bench's defaults are the constructor's: M=16, ef_construction=200, seed=100.
    index = vindex.Index(data.base.shape[1], capacity=len(data.base))
    index.add(data.base)
    for ef in EFS:
        ids, distances = index.search(data.queries, k=10, ef=ef)
        np.testing.assert_array_equal(ids, np.load(tmp_path / f"ids_ef{ef}.npy"))
        difference = data.base[ids].astype(np.float64) - data.queries[:, None, :]
        np.testing.assert_allclose(distances, (difference**2).sum(axis=2), rtol=1e-5)
