"""Shared runner for the Python producers (hnswlib, FAISS): one build, an ef sweep, a v2 run doc.

Timed exactly like `vindex-bench --algorithm hnsw` (tools/bench_run.cpp): build excluded from QPS;
per ef: `warmup` batch passes, QPS via timing.measure_qps over the library's native batch search
with 1 thread, id recall@k, then a separate per-query pass per sample for p50/p99. The last
batch's ids go to <ids-dir>/ids_ef<ef>.npy (uint64, padding = UINT64_MAX) so bench/sweep.py can
compute tie-aware recall the same way for every library.
"""

from __future__ import annotations

import argparse
import json
import resource
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Protocol

import numpy as np

import datasets
import envinfo
import qos
import recall
import schema
import timing

DEFAULT_EFS = (10, 16, 24, 32, 48, 64, 96, 128, 192, 256, 400)  # SPEC §12.1
NO_LABEL = np.iinfo(np.uint64).max


class Adapter(Protocol):
    """What a library must provide. All calls are single-threaded."""

    name: str
    version: str

    def build(
        self, base: np.ndarray, metric: str, m: int, ef_construction: int, seed: int
    ) -> None: ...

    def set_ef(self, ef: int) -> None: ...

    def batch(self, queries: np.ndarray, k: int) -> np.ndarray:
        """The library's own batch search result, unconverted (this call is what is timed)."""
        ...

    def labels(self, raw: np.ndarray) -> np.ndarray:
        """`batch`'s result as uint64 ids (n_queries, k), padding NO_LABEL. Not timed: the
        C++ side does no conversion either."""
        ...

    def single(self, query: np.ndarray, k: int) -> None: ...

    def search_stats(self, queries: np.ndarray, k: int) -> dict | None:
        """Mean per-query work at the current ef (an untimed pass), or None if the library
        exposes no counters. Keys: distance_computations, visited (or None), hops."""
        ...


@dataclass(frozen=True)
class Config:
    m: int = 16
    ef_construction: int = 200
    efs: tuple[int, ...] = DEFAULT_EFS
    k: int = 10
    runs: int = 3
    warmup: int = 1
    seed: int = 100
    sampling: timing.Sampling = field(default_factory=timing.Sampling)
    max_queries: int | None = None
    build: str | None = None  # hnswlib: "shipped" | "portable"
    build_flags: str | None = None

    def check(self) -> None:
        if self.m < 2 or self.ef_construction < 1 or self.k < 1 or self.runs < 1:
            raise ValueError("m >= 2, ef_construction >= 1, k >= 1 and runs >= 1 are required")
        if not self.efs or min(self.efs) < self.k:
            raise ValueError(f"every ef must be >= k ({self.k}), got {list(self.efs)}")


def package_name(adapter: Adapter) -> str:
    """The installed distribution to report the version of; `name` unless the adapter says."""
    return getattr(adapter, "package", adapter.name)


def peak_rss_bytes() -> int:
    """Peak resident set size of this process (ru_maxrss: bytes on macOS, KiB on Linux)."""
    rss = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    return int(rss if sys.platform == "darwin" else rss * 1024)


def run(
    adapter: Adapter,
    ds: datasets.Dataset,
    cfg: Config,
    *,
    ids_dir: Path | None = None,
    env: dict | None = None,
    seed_used: bool = True,
) -> dict:
    """Builds, sweeps and returns the schema v2 run document."""
    cfg.check()
    if cfg.k > ds.groundtruth.shape[1]:  # fail before the (possibly long) build
        raise ValueError(f"k {cfg.k} exceeds the ground-truth width {ds.groundtruth.shape[1]}")
    env = env or envinfo.collect_env(packages=("numpy", package_name(adapter)))
    n, dims = ds.base.shape
    nq = len(ds.queries)

    start = time.perf_counter()
    adapter.build(ds.base, ds.metric, cfg.m, cfg.ef_construction, cfg.seed)
    build_seconds = time.perf_counter() - start

    points = []
    for ef in cfg.efs:
        adapter.set_ef(ef)
        for _ in range(cfg.warmup):
            adapter.batch(ds.queries, cfg.k)
        last: dict[str, np.ndarray] = {}

        def one_pass(last: dict[str, np.ndarray] = last) -> float:
            t0 = time.perf_counter()
            last["ids"] = adapter.batch(ds.queries, cfg.k)
            return time.perf_counter() - t0

        measured = timing.measure_qps(one_pass, nq, cfg.sampling)
        ids = adapter.labels(last["ids"])
        latencies = []
        for _ in range(cfg.runs):
            for q in ds.queries:
                t1 = time.perf_counter()
                adapter.single(q, cfg.k)
                latencies.append((time.perf_counter() - t1) * 1e6)
        latencies.sort()
        if ids_dir is not None:
            ids_dir.mkdir(parents=True, exist_ok=True)
            np.save(ids_dir / f"ids_ef{ef}.npy", ids.astype(np.uint64))
        search_stats = adapter.search_stats(ds.queries, cfg.k)
        points.append(
            {
                "params": {"ef_search": ef},
                "recall_at_k": recall.id_recall(ids, ds.groundtruth, cfg.k),
                "recall_at_k_tie_aware": None,
                "unstable": measured["unstable"],
                "qps": measured["qps"],
                "latency_us": {
                    "p50": timing.percentile(latencies, 50),
                    "p99": timing.percentile(latencies, 99),
                    "n": len(latencies),
                    "pooled_over_runs": cfg.runs,
                },
                "search_stats": search_stats,
            }
        )

    label = f"{adapter.name}-{cfg.build}" if cfg.build else adapter.name
    doc = {
        "schema_version": 2,
        "kind": "run",
        "name": f"{label}-{ds.name}-M{cfg.m}-efc{cfg.ef_construction}",
        "library": {
            "name": adapter.name,
            "version": adapter.version,
            "build": cfg.build,
            "build_flags": cfg.build_flags,
        },
        "algorithm": "hnsw",
        "distance_kernel": None,
        "dataset": {
            "name": ds.name,
            "n_base": int(n),
            "n_queries": nq,
            "dims": int(dims),
            "metric": ds.metric,
        },
        "env": env,
        "config": {
            "k": cfg.k,
            "threads": 1,
            "runs": cfg.runs,
            "warmup": cfg.warmup,
            "min_sample_seconds": cfg.sampling.min_sample_seconds,
            "spread_threshold": cfg.sampling.spread_threshold,
            "max_reruns": cfg.sampling.max_reruns,
            "M": cfg.m,
            "ef_construction": cfg.ef_construction,
            "seed": cfg.seed if seed_used else None,
            "max_queries": cfg.max_queries,
            "timing": "batch QPS; per-query latency",
        },
        "build_seconds": build_seconds,
        "build_stats": None,
        "links_bytes": None,
        "peak_rss_bytes": peak_rss_bytes(),
        "points": points,
    }
    schema.validate(doc)
    return doc


def _efs(text: str) -> tuple[int, ...]:
    try:
        out = tuple(int(x) for x in text.split(","))
    except ValueError:
        raise argparse.ArgumentTypeError(f"expected comma-separated integers, got '{text}'")
    if not out or min(out) < 1:
        raise argparse.ArgumentTypeError(f"every ef must be >= 1, got '{text}'")
    return out


def parse_args(argv: list[str] | None = None, description: str = "") -> argparse.Namespace:
    """CLI shared by run_hnswlib.py and run_faiss.py (the arguments bench/sweep.py passes)."""
    p = argparse.ArgumentParser(description=description)
    p.add_argument("--dataset", required=True, choices=("siftsmall", "sift1m", "glove100"))
    p.add_argument("--data-dir", type=Path, default=envinfo.REPO / "data")
    p.add_argument("--m", type=int, default=16)
    p.add_argument("--ef-construction", type=int, default=200)
    p.add_argument("--ef-search", type=_efs, default=DEFAULT_EFS)
    p.add_argument("--k", type=int, default=10)
    p.add_argument("--runs", type=int, default=3)
    p.add_argument("--warmup", type=int, default=1)
    p.add_argument("--seed", type=int, default=100)
    p.add_argument("--min-sample-seconds", type=float, default=0.0)
    p.add_argument("--spread-threshold", type=float, default=0.10)
    p.add_argument("--max-reruns", type=int, default=2)
    p.add_argument("--max-queries", type=int)
    p.add_argument("--build", choices=("shipped", "portable"))
    p.add_argument("--build-flags")
    p.add_argument("--ids-dir", type=Path)
    p.add_argument("--out", type=Path, required=True, help="run document (JSON) to write")
    return p.parse_args(argv)


def main(adapter_factory, description: str, argv: list[str] | None = None) -> int:
    a = parse_args(argv, description)

    cfg = Config(
        m=a.m,
        ef_construction=a.ef_construction,
        efs=a.ef_search,
        k=a.k,
        runs=a.runs,
        warmup=a.warmup,
        seed=a.seed,
        sampling=timing.Sampling(a.runs, a.min_sample_seconds, a.spread_threshold, a.max_reruns),
        max_queries=a.max_queries,
        build=a.build,
        build_flags=a.build_flags,
    )
    try:
        cfg.check()
        adapter = adapter_factory()
        ds = datasets.load(a.dataset, a.data_dir, a.max_queries)
    except (ValueError, datasets.DatasetError, OSError, ImportError) as e:
        print(f"{Path(sys.argv[0]).name}: {e}", file=sys.stderr)
        return 2
    env = envinfo.collect_env(packages=("numpy", package_name(adapter)))
    env["pinning"] = qos.apply_qos_and_describe_pinning()
    doc = run(adapter, ds, cfg, ids_dir=a.ids_dir, env=env, seed_used=adapter.uses_seed)
    a.out.parent.mkdir(parents=True, exist_ok=True)
    a.out.write_text(json.dumps(doc, indent=2, sort_keys=True) + "\n")
    print(f"{doc['name']}: build {doc['build_seconds']:.2f}s")
    for pt in doc["points"]:
        print(
            f"  ef={pt['params']['ef_search']:>4}  recall@{a.k}={pt['recall_at_k']:.4f}  "
            f"QPS={pt['qps']['median']:.0f}  spread={pt['qps']['spread']:.3f}"
        )
    return 0
