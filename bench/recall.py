"""Recall from result ids, computed the same way for every library (ADR 0010).

Tie-aware recall follows ann-benchmarks: a returned id counts when its distance to the query is
at most the true k-th neighbour's distance + epsilon (1e-3). Distances are recomputed here in
float64 from the vectors, never taken from a library (their conventions differ):
- l2: true Euclidean distance (not squared), as ann-benchmarks uses
- cosine: 1 - cos(a, b)
- ip: -dot(a, b)
Padding ids (UINT64_MAX, negative, or >= n_base) are misses.
"""

from __future__ import annotations

import numpy as np

EPSILON = 1e-3


def _valid(ids: np.ndarray, n_base: int) -> np.ndarray:
    ids = np.asarray(ids)
    if ids.dtype.kind == "u":
        return ids < n_base
    return (ids >= 0) & (ids < n_base)


def true_distances(
    ids: np.ndarray, queries: np.ndarray, base: np.ndarray, metric: str
) -> np.ndarray:
    """float64 distances (n_queries, k) from each query to each id; +inf for padding ids."""
    ids = np.asarray(ids)
    if ids.ndim != 2 or ids.shape[0] != len(queries):
        raise ValueError(f"ids shape {ids.shape} does not match {len(queries)} queries")
    valid = _valid(ids, len(base))
    safe = np.where(valid, ids, 0).astype(np.int64)
    vecs = base[safe].astype(np.float64)  # (nq, k, d)
    q = np.asarray(queries, dtype=np.float64)[:, None, :]
    if metric == "l2":
        d = np.sqrt(((vecs - q) ** 2).sum(axis=-1))
    elif metric == "cosine":
        num = (vecs * q).sum(axis=-1)
        den = np.linalg.norm(vecs, axis=-1) * np.linalg.norm(q, axis=-1)
        with np.errstate(invalid="ignore", divide="ignore"):
            d = 1.0 - np.where(den > 0, num / den, 0.0)
    elif metric == "ip":
        d = -(vecs * q).sum(axis=-1)
    else:
        raise ValueError(f"unknown metric '{metric}'")
    return np.where(valid, d, np.inf)


def id_recall(ids: np.ndarray, gt_ids: np.ndarray, k: int) -> float:
    """Mean |top-k ∩ ground-truth top-k| / k (same as vindex::recall_at_k)."""
    ids = np.asarray(ids)[:, :k]
    gt = np.asarray(gt_ids)[:, :k]
    if ids.shape[0] != gt.shape[0] or ids.shape[1] < k or gt.shape[1] < k:
        raise ValueError(f"need {k} columns for {gt.shape[0]} queries, got {ids.shape}")
    valid = _valid(ids, np.iinfo(np.int64).max)
    hits = sum(
        len(set(row[ok].astype(np.int64).tolist()) & set(g.astype(np.int64).tolist()))
        for row, ok, g in zip(ids, valid, gt, strict=True)
    )
    return hits / (ids.shape[0] * k)


def tie_aware_recall(
    ids: np.ndarray,
    queries: np.ndarray,
    base: np.ndarray,
    gt_ids: np.ndarray,
    k: int,
    metric: str,
    epsilon: float = EPSILON,
) -> float:
    ids = np.asarray(ids)[:, :k]
    if ids.shape[1] < k:
        raise ValueError(f"ids have {ids.shape[1]} columns, need k = {k}")
    gt_kth = true_distances(np.asarray(gt_ids)[:, k - 1 : k], queries, base, metric)[:, 0]
    run = true_distances(ids, queries, base, metric)
    hits = (run <= gt_kth[:, None] + epsilon).sum()
    return float(hits) / (ids.shape[0] * k)
