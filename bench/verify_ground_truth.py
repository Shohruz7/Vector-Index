"""Explains brute-force recall < 1.0 against provided ground truth: counts distance ties.

For integer-valued datasets (SIFT), float64 distances are exact, so this computes the exact
top-k with the same (distance, id) tie-break as vindex's brute force and checks that every id
mismatch vs. the ground truth is an exact distance tie, not an error.

  uv run python verify_ground_truth.py --dataset sift1m      # ~2 minutes, ~2 GB RAM
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

import numpy as np

import datasets
import envinfo


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    p.add_argument("--dataset", required=True, choices=("siftsmall", "sift1m"))
    p.add_argument("--data-dir", type=Path, default=envinfo.REPO / "data")
    p.add_argument("--k", type=int, default=10)
    a = p.parse_args(argv)

    ds = datasets.load(a.dataset, a.data_dir)
    base = ds.base.astype(np.float64)
    queries = ds.queries.astype(np.float64)
    if not (np.all(base == np.round(base)) and np.all(queries == np.round(queries))):
        print("non-integer components: float64 distances are not exact here", file=sys.stderr)
        return 1
    base_sq = (base**2).sum(1)
    k = a.k
    hits = boundary_ties = id_mismatch = real_errors = 0
    for start in range(0, len(queries), 50):
        chunk = queries[start : start + 50]
        dist = (chunk**2).sum(1)[:, None] + base_sq[None, :] - 2.0 * chunk @ base.T
        for i, row in enumerate(dist):
            kth = np.partition(row, k - 1)[k - 1]
            cand = np.flatnonzero(row <= kth)
            ours = cand[np.lexsort((cand, row[cand]))][:k]
            gt = ds.groundtruth[start + i, :k]
            common = len(set(ours.tolist()) & set(gt.tolist()))
            hits += common
            boundary_ties += int(cand.size > k)
            if common < k:
                id_mismatch += 1
                real_errors += int(not np.array_equal(np.sort(row[ours]), np.sort(row[gt])))
    print(f"{a.dataset}: {len(queries)} queries, k={k}")
    print(f"  recall@{k} with (distance, id) tie-break: {hits / (k * len(queries))}")
    print(f"  queries with a tie at the k-th distance:  {boundary_ties}")
    print(f"  queries whose top-{k} ids differ from GT:  {id_mismatch}")
    print(f"  ...whose top-{k} distances differ (errors): {real_errors}")
    return 1 if real_errors else 0


if __name__ == "__main__":
    sys.exit(main())
