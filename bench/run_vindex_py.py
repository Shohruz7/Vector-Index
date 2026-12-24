"""vindex-through-Python producer: build once, sweep ef_search, write a schema v2 run document.

Measures what a Python caller sees. Named "vindex-py" so its files can't be taken for
`vindex-bench` runs, which stay the source of every claim; bench/sweep.py doesn't run it.
Run it with the bindings added to the environment:

    uv run --with ../python python run_vindex_py.py --dataset siftsmall --out /tmp/run.json

Single-threaded (build and search). Timing rules: bench/producer.py.
"""

from __future__ import annotations

import sys

import numpy as np

import producer


class VindexAdapter:
    name = "vindex-py"
    package = "vindex-hnsw"
    uses_seed = True

    def __init__(self) -> None:
        import vindex

        self._vindex = vindex
        self.version = vindex.__version__
        self._index = None
        self._ef = 0

    def build(self, base: np.ndarray, metric: str, m: int, ef_construction: int, seed: int) -> None:
        n, dims = base.shape
        index = self._vindex.Index(
            dims, metric, capacity=n, M=m, ef_construction=ef_construction, seed=seed
        )
        index.add(base)
        self._index = index

    def set_ef(self, ef: int) -> None:
        self._ef = ef

    def batch(self, queries: np.ndarray, k: int) -> np.ndarray:
        ids, _ = self._index.search(queries, k=k, ef=self._ef)
        return ids

    def labels(self, raw: np.ndarray) -> np.ndarray:
        return raw  # already uint64, padded with UINT64_MAX

    def single(self, query: np.ndarray, k: int) -> None:
        # Includes one Python call, as run_hnswlib.py does.
        self._index.search(query[np.newaxis, :], k=k, ef=self._ef)

    def search_stats(self, queries: np.ndarray, k: int) -> None:
        """The bindings expose no per-search counters."""


if __name__ == "__main__":
    sys.exit(producer.main(VindexAdapter, __doc__))
