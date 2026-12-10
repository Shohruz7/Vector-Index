"""hnswlib baseline: build once, sweep ef_search, write a results file (bench/SCHEMA.md).

Single-threaded (build and search), same query set and order as vindex-bench. QPS excludes
dataset loading and index build.
"""

from __future__ import annotations

import time
from pathlib import Path

import hnswlib
import numpy as np

import datasets
import envinfo
import schema

# SPEC §12.1 sweep.
DEFAULT_EFS = (10, 16, 24, 32, 48, 64, 96, 128, 192, 256, 400)


def _percentile(sorted_values: list[float], p: float) -> float:
    """Nearest-rank percentile (same definition as tools/bench_run.cpp)."""
    rank = int(np.ceil(p / 100 * len(sorted_values)))
    return sorted_values[min(max(rank, 1), len(sorted_values)) - 1]


def run(
    ds: datasets.Dataset,
    *,
    m: int = 16,
    ef_construction: int = 200,
    efs: tuple[int, ...] = DEFAULT_EFS,
    k: int = 10,
    runs: int = 3,
    warmup: int = 1,
    seed: int = 100,
    max_queries: int | None = None,
    env: dict | None = None,
) -> dict:
    """Builds an hnswlib index on ds and returns the results document."""
    env = env or envinfo.collect_env()
    space = {"l2": "l2", "cosine": "cosine"}[ds.metric]
    n, dims = ds.base.shape

    index = hnswlib.Index(space=space, dim=dims)
    start = time.perf_counter()
    index.init_index(max_elements=n, ef_construction=ef_construction, M=m, random_seed=seed)
    index.add_items(ds.base, np.arange(n), num_threads=1)
    build_seconds = time.perf_counter() - start
    index.set_num_threads(1)

    points = []
    for ef in efs:
        index.set_ef(ef)
        for _ in range(warmup):
            index.knn_query(ds.queries, k=k, num_threads=1)
        qps, latencies, recall = [], [], None
        for _ in range(runs):
            t0 = time.perf_counter()
            labels, _ = index.knn_query(ds.queries, k=k, num_threads=1)
            qps.append(len(ds.queries) / (time.perf_counter() - t0))
            r = datasets.recall_at_k(labels, ds.groundtruth, k)
            if recall is not None and r != recall:
                raise RuntimeError(f"hnswlib recall changed between runs at ef={ef}")
            recall = r
            for q in ds.queries:  # per-query latency (includes one Python call each)
                t1 = time.perf_counter()
                index.knn_query(q[np.newaxis, :], k=k, num_threads=1)
                latencies.append((time.perf_counter() - t1) * 1e6)
        latencies.sort()
        points.append(
            {
                "params": {"ef_search": ef},
                "recall_at_k": recall,
                "qps": {"median": float(np.median(qps)), "samples": qps},
                "latency_us": {
                    "p50": _percentile(latencies, 50),
                    "p99": _percentile(latencies, 99),
                    "n": len(latencies),
                    "pooled_over_runs": runs,
                },
            }
        )

    doc = {
        "schema_version": 1,  # v2 run documents arrive in M3 step 5
        "name": f"hnswlib-{ds.name}",
        "library": {"name": "hnswlib", "version": env["packages"].get("hnswlib", "unknown")},
        "algorithm": "hnsw",
        "dataset": {
            "name": ds.name,
            "n_base": int(n),
            "n_queries": len(ds.queries),
            "dims": int(dims),
            "metric": ds.metric,
        },
        "env": env,
        "config": {
            "k": k,
            "threads": 1,
            "runs": runs,
            "warmup": warmup,
            "M": m,
            "ef_construction": ef_construction,
            "seed": seed,
            "max_queries": max_queries,
            "timing": "batch QPS; per-query latency",
        },
        "build_seconds": build_seconds,
        "points": points,
    }
    schema.validate(doc)
    return doc


def default_output_path(out_dir: Path, dataset: str, env: dict) -> Path:
    return (
        Path(out_dir) / f"hnswlib-{dataset}-{envinfo.date_stamp(env)}-{envinfo.short_sha(env)}.json"
    )
