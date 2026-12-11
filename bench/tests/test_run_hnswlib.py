from __future__ import annotations

from pathlib import Path

import numpy as np
import pytest

import datasets
import envinfo
import producer
import run_faiss
import run_hnswlib
import timing


def _cfg(**kw) -> producer.Config:
    base = {"m": 8, "ef_construction": 50, "efs": (10, 64), "runs": 2, "warmup": 0}
    return producer.Config(**{**base, **kw}, sampling=timing.Sampling(runs=2))


@pytest.mark.parametrize("adapter", [run_hnswlib.HnswlibAdapter, run_faiss.FaissAdapter])
def test_producer_writes_valid_v2_run_and_ids(
    adapter, tiny_siftsmall: Path, tmp_path: Path
) -> None:
    ds = datasets.load("siftsmall", tiny_siftsmall)
    doc = producer.run(adapter(), ds, _cfg(), ids_dir=tmp_path / "ids")
    assert doc["kind"] == "run" and doc["config"]["threads"] == 1
    assert [p["params"]["ef_search"] for p in doc["points"]] == [10, 64]
    assert doc["points"][1]["recall_at_k"] >= 0.95  # 500 points, ef=64: near exact
    assert all(p["recall_at_k_tie_aware"] is None for p in doc["points"])
    ids = np.load(tmp_path / "ids" / "ids_ef64.npy")
    assert ids.dtype == np.uint64 and ids.shape == (20, 10)
    assert doc["peak_rss_bytes"] > 0 and doc["links_bytes"] is None


def test_faiss_reports_its_own_counters(tiny_siftsmall: Path) -> None:
    ds = datasets.load("siftsmall", tiny_siftsmall)
    doc = producer.run(run_faiss.FaissAdapter(), ds, _cfg())
    small, large = (p["search_stats"] for p in doc["points"])
    for st in (small, large):
        assert st["distance_computations"] > 0 and st["hops"] > 0 and st["visited"] is None
    assert large["distance_computations"] > small["distance_computations"]  # ef 64 vs ef 10


def test_hnswlib_has_no_counters(tiny_siftsmall: Path) -> None:
    ds = datasets.load("siftsmall", tiny_siftsmall)
    doc = producer.run(run_hnswlib.HnswlibAdapter(), ds, _cfg())
    assert all(p["search_stats"] is None for p in doc["points"])


def test_ef_below_k_or_k_too_wide_fails_before_building(tiny_siftsmall: Path) -> None:
    ds = datasets.load("siftsmall", tiny_siftsmall)
    with pytest.raises(ValueError, match="ef must be >= k"):
        producer.run(run_hnswlib.HnswlibAdapter(), ds, _cfg(efs=(5,)))
    with pytest.raises(ValueError, match="ground-truth width"):
        producer.run(run_hnswlib.HnswlibAdapter(), ds, _cfg(k=101, efs=(200,)))


def test_faiss_is_single_threaded() -> None:
    a = run_faiss.FaissAdapter()
    assert a._faiss.omp_get_max_threads() == 1


def test_env_has_core_fields() -> None:
    env = envinfo.collect_env()
    for key in ("git_commit", "git_dirty", "cpu_model", "arch", "os", "timestamp_utc"):
        assert key in env
    assert env["cpu_model"] != ""
