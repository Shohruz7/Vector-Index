from __future__ import annotations

from pathlib import Path

import numpy as np
import pytest


def write_vecs(path: Path, rows: np.ndarray, dtype: str) -> None:
    """Writes .fvecs ('<f4') / .ivecs ('<i4'): each row prefixed by its int32 dim."""
    path.parent.mkdir(parents=True, exist_ok=True)
    rows = np.asarray(rows)
    dims = np.full((rows.shape[0], 1), rows.shape[1], dtype="<i4")
    body = np.ascontiguousarray(rows.astype(dtype)).view("<i4")
    np.hstack([dims, body]).astype("<i4").tofile(path)


@pytest.fixture
def tiny_siftsmall(tmp_path: Path) -> Path:
    """A 500 x 8 'siftsmall' with exact ground truth; returns the data dir."""
    rng = np.random.default_rng(0)
    base = rng.standard_normal((500, 8), dtype=np.float32)
    queries = rng.standard_normal((20, 8), dtype=np.float32)
    d2 = ((queries[:, None, :] - base[None, :, :]) ** 2).sum(-1)
    gt = np.argsort(d2, axis=1, kind="stable")[:, :100]
    d = tmp_path / "data" / "siftsmall"
    write_vecs(d / "siftsmall_base.fvecs", base, "<f4")
    write_vecs(d / "siftsmall_query.fvecs", queries, "<f4")
    write_vecs(d / "siftsmall_groundtruth.ivecs", gt, "<i4")
    return tmp_path / "data"
