from __future__ import annotations

import numpy as np
import pytest

import recall

# 1-D points make every distance obvious: base[i] = i (so distance = |q - i|).
BASE = np.arange(10, dtype=np.float32).reshape(-1, 1)


def test_l2_uses_true_euclidean_distance_in_float64() -> None:
    q = np.array([[0.0]], dtype=np.float32)
    d = recall.true_distances(np.array([[3, 4]]), q, BASE, "l2")
    assert d.dtype == np.float64
    assert d.tolist() == [[3.0, 4.0]]  # not 9, 16


def test_padding_ids_are_infinite_and_misses() -> None:
    q = np.array([[0.0]], dtype=np.float32)
    ids = np.array([[0, np.iinfo(np.uint64).max]], dtype=np.uint64)
    assert np.isinf(recall.true_distances(ids, q, BASE, "l2")[0, 1])
    gt = np.array([[0, 1]])
    assert recall.tie_aware_recall(ids, q, BASE, gt, 2, "l2") == 0.5
    assert recall.id_recall(ids, gt, 2) == 0.5
    assert recall.id_recall(np.array([[0, -1]]), gt, 2) == 0.5


def test_a_tie_counts_for_tie_aware_but_not_id_recall() -> None:
    # Query at 4.5: 4 and 5 are both at distance 0.5. The ground truth (k=1) says 4; a library
    # returning 5 is equally right.
    q = np.array([[4.5]], dtype=np.float32)
    gt = np.array([[4]])
    ids = np.array([[5]])
    assert recall.id_recall(ids, gt, 1) == 0.0
    assert recall.tie_aware_recall(ids, q, BASE, gt, 1, "l2") == 1.0


def test_epsilon_boundary() -> None:
    base = np.array([[0.0], [1.0], [1.001], [1.0011]], dtype=np.float64)
    q = np.array([[0.0]])
    gt = np.array([[0, 1]])  # k = 2: the k-th true distance is 1.0
    assert recall.tie_aware_recall(np.array([[0, 2]]), q, base, gt, 2, "l2") == 1.0  # 1.001
    assert recall.tie_aware_recall(np.array([[0, 3]]), q, base, gt, 2, "l2") == 0.5  # 1.0011


def test_duplicate_vectors_count_as_ties() -> None:
    base = np.array([[1.0], [1.0], [1.0], [5.0]])
    q = np.array([[0.0]])
    gt = np.array([[0, 1]])
    assert recall.tie_aware_recall(np.array([[2, 1]]), q, base, gt, 2, "l2") == 1.0
    assert recall.id_recall(np.array([[2, 1]]), gt, 2) == 0.5


def test_k_larger_than_distinct_distances() -> None:
    base = np.zeros((5, 2))
    q = np.zeros((1, 2))
    gt = np.array([[0, 1, 2, 3]])
    assert recall.tie_aware_recall(np.array([[4, 3, 2, 1]]), q, base, gt, 4, "l2") == 1.0


def test_cosine_and_ip() -> None:
    base = np.array([[1.0, 0.0], [0.0, 2.0], [-1.0, 0.0]])
    q = np.array([[2.0, 0.0]])
    d = recall.true_distances(np.array([[0, 1, 2]]), q, base, "cosine")
    assert d[0].tolist() == pytest.approx([0.0, 1.0, 2.0])
    d = recall.true_distances(np.array([[0, 1, 2]]), q, base, "ip")
    assert d[0].tolist() == pytest.approx([-2.0, 0.0, 2.0])


def test_tie_aware_is_at_least_id_recall_on_random_data() -> None:
    rng = np.random.default_rng(3)
    base = rng.standard_normal((300, 8)).astype(np.float32)
    q = rng.standard_normal((20, 8)).astype(np.float32)
    d2 = ((q[:, None, :] - base[None]) ** 2).sum(-1)
    gt = np.argsort(d2, axis=1, kind="stable")[:, :10]
    noisy = gt.copy()
    noisy[:, 7:] = rng.integers(0, 300, size=(20, 3))
    assert recall.tie_aware_recall(noisy, q, base, gt, 10, "l2") >= recall.id_recall(noisy, gt, 10)
    assert recall.tie_aware_recall(gt, q, base, gt, 10, "l2") == 1.0


def test_shape_errors() -> None:
    with pytest.raises(ValueError):
        recall.true_distances(np.zeros((2, 1), dtype=int), np.zeros((3, 1)), BASE, "l2")
    with pytest.raises(ValueError):
        recall.true_distances(np.zeros((1, 1), dtype=int), np.zeros((1, 1)), BASE, "hamming")
    with pytest.raises(ValueError):
        recall.tie_aware_recall(
            np.zeros((1, 1), dtype=int), np.zeros((1, 1)), BASE, [[0, 1]], 2, "l2"
        )
