"""hnswlib producer: build once, sweep ef_search, write a schema v2 run document.

bench/sweep.py runs this with the interpreter of a harness-built environment
(bench/hnswlib_envs.py) and passes --build shipped|portable plus the matching --build-flags.
Single-threaded (build and search). Timing rules: bench/producer.py.
"""

from __future__ import annotations

import sys
from importlib import metadata

import numpy as np

import producer


class HnswlibAdapter:
    name = "hnswlib"
    uses_seed = True  # init_index(random_seed=...)

    def __init__(self) -> None:
        import hnswlib

        self._hnswlib = hnswlib
        self.version = metadata.version("hnswlib")
        self._index = None

    def build(self, base: np.ndarray, metric: str, m: int, ef_construction: int, seed: int) -> None:
        space = {"l2": "l2", "cosine": "cosine", "ip": "ip"}[metric]
        n, dims = base.shape
        index = self._hnswlib.Index(space=space, dim=dims)
        index.init_index(max_elements=n, ef_construction=ef_construction, M=m, random_seed=seed)
        index.add_items(base, np.arange(n), num_threads=1)
        index.set_num_threads(1)
        self._index = index

    def set_ef(self, ef: int) -> None:
        self._index.set_ef(ef)

    def batch(self, queries: np.ndarray, k: int) -> np.ndarray:
        labels, _ = self._index.knn_query(queries, k=k, num_threads=1)
        return labels

    def labels(self, raw: np.ndarray) -> np.ndarray:
        return raw.astype(np.uint64)

    def single(self, query: np.ndarray, k: int) -> None:
        # Includes one Python call (a few µs); recorded as such in bench/SCHEMA.md.
        self._index.knn_query(query[np.newaxis, :], k=k, num_threads=1)

    def search_stats(self, queries: np.ndarray, k: int) -> None:
        """hnswlib's Python API exposes no per-search counters."""


if __name__ == "__main__":
    sys.exit(producer.main(HnswlibAdapter, __doc__))
