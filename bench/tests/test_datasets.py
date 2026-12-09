from __future__ import annotations

from pathlib import Path

import numpy as np
import pytest
from conftest import write_vecs

import datasets


def test_fvecs_round_trip(tmp_path: Path) -> None:
    x = np.array([[1.0, -2.5, 3.0], [0.0, 1e-7, -1e30]], dtype=np.float32)
    write_vecs(tmp_path / "a.fvecs", x, "<f4")
    np.testing.assert_array_equal(datasets.read_fvecs(tmp_path / "a.fvecs"), x)


def test_ivecs_round_trip(tmp_path: Path) -> None:
    x = np.array([[7, 0, 2147483647], [1, 2, 3]])
    write_vecs(tmp_path / "a.ivecs", x, "<i4")
    np.testing.assert_array_equal(datasets.read_ivecs(tmp_path / "a.ivecs"), x)


@pytest.mark.parametrize(
    ("payload", "message"),
    [
        (b"", "empty file"),
        (np.array([0, 0], dtype="<i4").tobytes(), "invalid dim 0"),
        (np.array([2, 0, 0, 2, 0], dtype="<i4").tobytes(), "truncated"),
        (np.array([2, 0, 0, 1, 0, 0], dtype="<i4").tobytes(), "row 1 has dim 1"),
        (np.array([1, 0], dtype="<i4").tobytes() + b"\x00", "not a multiple of 4"),
    ],
)
def test_rejects_malformed(tmp_path: Path, payload: bytes, message: str) -> None:
    p = tmp_path / "bad.fvecs"
    p.write_bytes(payload)
    with pytest.raises(datasets.DatasetError, match=message):
        datasets.read_fvecs(p)


def test_rejects_missing_and_negative(tmp_path: Path) -> None:
    with pytest.raises(datasets.DatasetError, match="no such file"):
        datasets.read_fvecs(tmp_path / "nope.fvecs")
    write_vecs(tmp_path / "n.ivecs", np.array([[1, -1]]), "<i4")
    with pytest.raises(datasets.DatasetError, match="negative"):
        datasets.read_ivecs(tmp_path / "n.ivecs")


def test_load_and_max_queries(tiny_siftsmall: Path) -> None:
    ds = datasets.load("siftsmall", tiny_siftsmall, max_queries=5)
    assert ds.base.shape == (500, 8)
    assert ds.queries.shape == (5, 8)
    assert ds.groundtruth.shape == (5, 100)
    assert ds.metric == "l2"
    with pytest.raises(datasets.DatasetError, match="unknown dataset"):
        datasets.load("mnist", tiny_siftsmall)


def test_recall_at_k() -> None:
    gt = np.array([[1, 2, 3, 4], [5, 6, 7, 8]])
    assert datasets.recall_at_k(np.array([[1, 9, 3, 10], [11, 12, 13, 14]]), gt, 4) == 0.25
    assert datasets.recall_at_k(np.array([[2, 1], [6, 5]]), gt, 2) == 1.0
    with pytest.raises(ValueError):
        datasets.recall_at_k(gt, gt, 0)
    with pytest.raises(ValueError):
        datasets.recall_at_k(gt, gt, 5)
