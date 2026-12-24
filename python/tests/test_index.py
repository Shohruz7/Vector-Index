"""The Python API of vindex.Index."""

import importlib.metadata

import numpy as np
import pytest

import vindex

DIMS = 8


def random_vectors(n, dims=DIMS, seed=1):
    return np.random.default_rng(seed).standard_normal((n, dims)).astype(np.float32)


def test_version_matches_the_installed_package():
    assert vindex.__version__ == importlib.metadata.version("vindex")


def test_properties():
    index = vindex.Index(DIMS, "angular", capacity=10)
    assert (index.dims, index.metric, index.capacity, len(index)) == (DIMS, "cosine", 10, 0)
    assert vindex.Index(DIMS, capacity=1).metric == "l2"


@pytest.mark.parametrize(
    "kwargs, error",
    [
        ({"dims": 0, "capacity": 1}, vindex.InvalidArgument),
        ({"dims": DIMS, "capacity": 0}, vindex.InvalidArgument),
        ({"dims": DIMS, "capacity": 1, "M": 1}, vindex.InvalidArgument),
        ({"dims": DIMS, "capacity": 1, "ef_construction": 0}, vindex.InvalidArgument),
        ({"dims": DIMS, "capacity": 1, "metric": "hamming"}, vindex.InvalidArgument),
        ({"dims": -1, "capacity": 1}, TypeError),
        ({"dims": DIMS}, TypeError),
    ],
)
def test_constructor_errors(kwargs, error):
    with pytest.raises(error):
        vindex.Index(**kwargs)


def test_add_accepts_default_int64_and_uint64_ids():
    index = vindex.Index(DIMS, capacity=30)
    x = random_vectors(30)
    index.add(x[:10])
    index.add(x[10:20], ids=np.arange(100, 110, dtype=np.int64), threads=4)
    index.add(x[20:], ids=np.arange(200, 210, dtype=np.uint64))
    assert len(index) == 30


def test_add_accepts_read_only_empty_and_length_one_axes():
    index = vindex.Index(DIMS, capacity=10)
    x = random_vectors(4)
    x.flags.writeable = False
    index.add(x)
    index.add(np.empty((0, DIMS), np.float32), ids=np.empty(0, np.int64))
    index.add(np.empty((5, DIMS), np.float32)[:0:2])  # empty, odd strides
    one_row = random_vectors(6, seed=2)[::6]  # one row, a stride that is never used
    index.add(one_row)
    assert len(index) == 5


def misaligned(rows):
    raw = bytearray(rows * DIMS * 4 + 1)
    return np.frombuffer(raw, np.float32, offset=1).reshape(rows, DIMS)


GOOD = random_vectors(4)


@pytest.mark.parametrize(
    "kwargs, error, message",
    [
        ({"vectors": GOOD.astype(np.float64)}, TypeError, "float32.*float64"),
        ({"vectors": GOOD.astype(">f4")}, TypeError, None),
        ({"vectors": GOOD[0]}, TypeError, "2-D"),
        ({"vectors": GOOD[None]}, TypeError, "2-D"),
        ({"vectors": np.asfortranarray(GOOD)}, TypeError, "C-contiguous"),
        ({"vectors": GOOD[::2]}, TypeError, "C-contiguous"),
        ({"vectors": misaligned(4)}, TypeError, "aligned"),
        ({"vectors": GOOD.tolist()}, TypeError, None),
        ({"vectors": random_vectors(4, DIMS + 1)}, vindex.InvalidArgument, "9 dims"),
        ({"vectors": GOOD, "ids": np.arange(3)}, vindex.InvalidArgument, "3 ids for 4"),
        ({"vectors": GOOD, "ids": np.arange(4) - 1}, vindex.InvalidArgument, "negative"),
        ({"vectors": GOOD, "ids": np.arange(4.0)}, TypeError, "int64 or uint64"),
        ({"vectors": GOOD, "ids": np.arange(4, dtype=np.int32)}, TypeError, "int64 or uint64"),
        ({"vectors": GOOD, "ids": np.arange(8).reshape(4, 2)}, TypeError, "1-D"),
        ({"vectors": GOOD, "ids": np.arange(8)[::2]}, TypeError, "C-contiguous"),
        ({"vectors": GOOD, "ids": np.array([7, 7, 8, 9])}, vindex.InvalidArgument, "row 1"),
        (
            {"vectors": GOOD, "ids": np.array([1, 2, 3, vindex.NO_LABEL], np.uint64)},
            vindex.InvalidArgument,
            "row 3",
        ),
        ({"vectors": random_vectors(11)}, vindex.InvalidArgument, "do not fit"),
        ({"vectors": GOOD * np.float32(1e30)}, vindex.InvalidArgument, "row 0.*too large"),
        ({"vectors": GOOD, "threads": 0}, vindex.InvalidArgument, "threads"),
        ({"vectors": GOOD[:0], "threads": 0}, vindex.InvalidArgument, "threads"),
    ],
)
def test_add_errors(kwargs, error, message):
    index = vindex.Index(DIMS, capacity=10)
    with pytest.raises(error, match=message):
        index.add(**kwargs)


def test_invalid_argument_is_a_value_error():
    assert issubclass(vindex.InvalidArgument, ValueError)


@pytest.mark.parametrize("threads", [1, 4])
def test_partial_add_can_be_retried(threads):
    index = vindex.Index(DIMS, capacity=200)
    x = random_vectors(200)
    bad = x.copy()
    bad[120, 3] = np.nan
    with pytest.raises(vindex.InvalidArgument, match="row 120.*not finite"):
        index.add(bad, threads=threads)
    if threads == 1:
        assert len(index) == 120
    # The documented retry: every row again, one at a time, ignoring duplicate ids.
    for i in range(200):
        try:
            index.add(x[i : i + 1], ids=np.array([i]))
        except vindex.InvalidArgument as e:
            assert "label" in str(e)
    assert len(index) == 200
