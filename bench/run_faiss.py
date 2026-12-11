"""FAISS producer (IndexHNSWFlat): build once, sweep efSearch, write a schema v2 run document.

Single-threaded: faiss.omp_set_num_threads(1) before anything else (checked). efConstruction is
set before add(); efSearch per point. Cosine uses inner product on normalised vectors.
FAISS draws HNSW levels from its own fixed seed, so config.seed is recorded as null.
Timing rules: bench/producer.py.
"""

from __future__ import annotations

import sys

import numpy as np

import producer


class FaissAdapter:
    name = "faiss-cpu"
    uses_seed = False

    def __init__(self) -> None:
        import faiss

        faiss.omp_set_num_threads(1)
        if faiss.omp_get_max_threads() != 1:
            raise RuntimeError("faiss: could not limit OpenMP to 1 thread")
        self._faiss = faiss
        self.version = faiss.__version__
        self._index = None
        self._normalise = False

    def build(self, base: np.ndarray, metric: str, m: int, ef_construction: int, seed: int) -> None:
        f = self._faiss
        dims = base.shape[1]
        if metric == "l2":
            index = f.IndexHNSWFlat(dims, m)
        elif metric in ("cosine", "ip"):
            index = f.IndexHNSWFlat(dims, m, f.METRIC_INNER_PRODUCT)
        else:
            raise ValueError(f"unknown metric '{metric}'")
        self._normalise = metric == "cosine"
        index.hnsw.efConstruction = ef_construction
        index.add(self._prep(base))
        self._index = index

    def _prep(self, x: np.ndarray) -> np.ndarray:
        x = np.ascontiguousarray(x, dtype=np.float32)
        if self._normalise:
            x = x.copy()
            self._faiss.normalize_L2(x)
        return x

    def set_ef(self, ef: int) -> None:
        self._index.hnsw.efSearch = ef

    def batch(self, queries: np.ndarray, k: int) -> np.ndarray:
        _, ids = self._index.search(self._prep(queries), k)
        return ids

    def labels(self, raw: np.ndarray) -> np.ndarray:
        out = raw.astype(np.int64).astype(np.uint64)  # negative (padding) wraps to a huge value
        out[raw < 0] = producer.NO_LABEL
        return out

    def single(self, query: np.ndarray, k: int) -> None:
        self._index.search(self._prep(query[np.newaxis, :]), k)

    def search_stats(self, queries: np.ndarray, k: int) -> dict:
        """FAISS's own HNSW counters over one untimed batch: ndis (distances) and nhops."""
        stats = self._faiss.cvar.hnsw_stats
        stats.reset()
        self._index.search(self._prep(queries), k)
        n = len(queries)
        return {
            "distance_computations": stats.ndis / n,
            "visited": None,  # FAISS does not count visited nodes separately
            "hops": stats.nhops / n,
        }


if __name__ == "__main__":
    sys.exit(producer.main(FaissAdapter, __doc__))
