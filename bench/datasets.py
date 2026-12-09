"""Dataset loading for the comparison harness (same files as the C++ loaders)."""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path

import numpy as np


class DatasetError(ValueError):
    """A dataset file is missing or malformed."""


@dataclass(frozen=True)
class Dataset:
    name: str
    base: np.ndarray  # float32, (n_base, dims), C-contiguous
    queries: np.ndarray  # float32, (n_queries, dims)
    groundtruth: np.ndarray  # int64, (n_queries, gt_width)
    metric: str  # "l2" | "cosine"


def _read_vecs(path: Path, dtype: str) -> np.ndarray:
    """Reads .fvecs ('<f4') or .ivecs ('<i4'): each row is an int32 dim, then dim values."""
    if not path.is_file():
        raise DatasetError(f"{path}: no such file")
    size = path.stat().st_size
    if size == 0:
        raise DatasetError(f"{path}: empty file")
    if size % 4 != 0:  # np.fromfile would silently drop 1-3 trailing bytes
        raise DatasetError(f"{path}: truncated ({size} bytes is not a multiple of 4)")
    raw = np.fromfile(path, dtype="<i4")
    dims = int(raw[0])
    if dims <= 0 or dims > 65536:
        raise DatasetError(f"{path}: invalid dim {dims}")
    if raw.size % (dims + 1) != 0:
        raise DatasetError(f"{path}: truncated (size is not a multiple of the row size)")
    rows = raw.reshape(-1, dims + 1)
    bad = np.flatnonzero(rows[:, 0] != dims)
    if bad.size:
        raise DatasetError(f"{path}: row {bad[0]} has dim {rows[bad[0], 0]}, expected {dims}")
    return np.ascontiguousarray(rows[:, 1:]).view(dtype)


def read_fvecs(path: Path) -> np.ndarray:
    return _read_vecs(Path(path), "<f4").astype(np.float32, copy=False)


def read_ivecs(path: Path) -> np.ndarray:
    out = _read_vecs(Path(path), "<i4")
    if (out < 0).any():
        raise DatasetError(f"{path}: negative id")
    return out.astype(np.int64)


def load(name: str, data_dir: Path, max_queries: int | None = None) -> Dataset:
    """Loads a dataset by name from the layout scripts/fetch_data.sh produces."""
    data_dir = Path(data_dir)
    if name in ("siftsmall", "sift1m"):
        prefix = "siftsmall" if name == "siftsmall" else "sift"
        d = data_dir / name
        base = read_fvecs(d / f"{prefix}_base.fvecs")
        queries = read_fvecs(d / f"{prefix}_query.fvecs")
        gt = read_ivecs(d / f"{prefix}_groundtruth.ivecs")
        metric = "l2"
    elif name == "glove100":
        import h5py

        path = data_dir / "glove100" / "glove-100-angular.hdf5"
        if not path.exists():
            raise DatasetError(f"{path}: no such file (run `make data`)")
        with h5py.File(path, "r") as f:
            base = np.asarray(f["train"], dtype=np.float32)
            queries = np.asarray(f["test"], dtype=np.float32)
            gt = np.asarray(f["neighbors"], dtype=np.int64)
        metric = "cosine"
    else:
        raise DatasetError(f"unknown dataset '{name}' (expected siftsmall, sift1m or glove100)")

    if queries.shape[1] != base.shape[1]:
        raise DatasetError(f"{name}: query dims {queries.shape[1]} != base dims {base.shape[1]}")
    if gt.shape[0] != queries.shape[0]:
        raise DatasetError(
            f"{name}: {gt.shape[0]} ground-truth rows for {queries.shape[0]} queries"
        )
    if max_queries is not None:
        queries, gt = queries[:max_queries], gt[:max_queries]
    return Dataset(name, np.ascontiguousarray(base), np.ascontiguousarray(queries), gt, metric)


def recall_at_k(results: np.ndarray, groundtruth: np.ndarray, k: int) -> float:
    """Mean over queries of |first k results ∩ first k ground truth| / k (same as the C++ one)."""
    if k <= 0 or k > results.shape[1] or k > groundtruth.shape[1]:
        raise ValueError(f"invalid k={k} for widths {results.shape[1]}, {groundtruth.shape[1]}")
    if results.shape[0] != groundtruth.shape[0] or results.shape[0] == 0:
        raise ValueError("results and ground truth must have the same, non-zero number of rows")
    hits = sum(
        len(set(r[:k].tolist()) & set(g[:k].tolist()))
        for r, g in zip(results, groundtruth, strict=True)
    )
    return hits / (k * results.shape[0])
