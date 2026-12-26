"""The Python API of vindex.Index."""

import gc
import importlib.metadata
import subprocess
import sys
import textwrap
import threading
import time
from pathlib import Path

import numpy as np
import pytest

import vindex

DIMS = 8


def random_vectors(n, dims=DIMS, seed=1):
    return np.random.default_rng(seed).standard_normal((n, dims)).astype(np.float32)


def test_version_matches_the_installed_package():
    assert vindex.__version__ == importlib.metadata.version("vindex-hnsw")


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
        ({"vectors": GOOD.astype(">f4")}, TypeError, "native byte order.*ascontiguousarray"),
        ({"vectors": GOOD[0]}, TypeError, "2-D.*newaxis"),
        ({"vectors": None}, TypeError, "ascontiguousarray"),
        ({"vectors": GOOD[None]}, TypeError, "2-D"),
        ({"vectors": np.asfortranarray(GOOD)}, TypeError, "C-contiguous"),
        ({"vectors": GOOD[::2]}, TypeError, "C-contiguous"),
        ({"vectors": misaligned(4)}, TypeError, "aligned"),
        ({"vectors": GOOD.tolist()}, TypeError, "ascontiguousarray"),
        ({"vectors": GOOD, "ids": [0, 1, 2, 3]}, TypeError, "ids.*np.asarray"),
        ({"vectors": random_vectors(4, DIMS + 1)}, vindex.InvalidArgument, "9 dims"),
        ({"vectors": GOOD, "ids": np.arange(3)}, vindex.InvalidArgument, "3 ids for 4"),
        ({"vectors": GOOD, "ids": np.arange(4) - 1}, vindex.InvalidArgument, "negative"),
        ({"vectors": GOOD, "ids": np.arange(4.0)}, TypeError, "got float64$"),
        ({"vectors": GOOD, "ids": np.arange(4, dtype=np.int32)}, TypeError, "int32.*np.asarray"),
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
    # Only a bad row (the message names it) may leave earlier rows behind.
    if not (message or "").startswith("row "):
        assert len(index) == 0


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


def test_default_ids_collide_after_a_partial_add():
    index = vindex.Index(DIMS, capacity=20)
    index.add(random_vectors(2), ids=np.array([2, 3]))
    with pytest.raises(vindex.InvalidArgument, match="row 0.*label"):
        index.add(random_vectors(2))


def exact_distances(metric, base, queries):
    """Distances from every query to every base vector, as the index defines them (SPEC 4)."""
    base, queries = base.astype(np.float64), queries.astype(np.float64)
    if metric == "l2":
        return ((queries[:, None, :] - base[None, :, :]) ** 2).sum(axis=2)
    if metric == "cosine":
        base = base / np.linalg.norm(base, axis=1, keepdims=True)
        queries = queries / np.linalg.norm(queries, axis=1, keepdims=True)
        return 1 - queries @ base.T
    return -(queries @ base.T)


@pytest.mark.parametrize("metric", ["l2", "ip", "cosine"])
def test_search_matches_brute_force(metric):
    base, queries = random_vectors(200), random_vectors(20, seed=2)
    index = vindex.Index(DIMS, metric, capacity=200)
    index.add(base)
    ids, distances = index.search(queries, k=5, ef=200)
    assert (ids.shape, ids.dtype) == ((20, 5), np.uint64)
    assert (distances.shape, distances.dtype) == ((20, 5), np.float32)
    exact = exact_distances(metric, base, queries)
    np.testing.assert_array_equal(ids, np.argsort(exact, axis=1)[:, :5])
    np.testing.assert_allclose(distances, np.sort(exact, axis=1)[:, :5], rtol=1e-5, atol=1e-6)


def test_short_rows_are_padded():
    index = vindex.Index(DIMS, capacity=10)
    ids, distances = index.search(random_vectors(2), k=3, ef=10)
    assert (ids == vindex.NO_LABEL).all() and np.isinf(distances).all()
    index.add(random_vectors(2), ids=np.array([5, 6]))
    ids, distances = index.search(random_vectors(2), k=3, ef=10)
    assert set(ids[0, :2]) == {5, 6}
    assert (ids[:, 2] == vindex.NO_LABEL).all() and np.isinf(distances[:, 2]).all()


def test_empty_query_batch():
    index = vindex.Index(DIMS, capacity=1)
    ids, distances = index.search(np.empty((0, DIMS), np.float32), k=3, ef=10, threads=4)
    assert ids.shape == distances.shape == (0, 3)


@pytest.mark.parametrize(
    "kwargs, error, message",
    [
        ({"queries": GOOD.astype(np.float64)}, TypeError, "float32"),
        ({"queries": GOOD[0]}, TypeError, "2-D.*newaxis"),
        ({"queries": None}, TypeError, "ascontiguousarray"),
        ({"queries": np.asfortranarray(GOOD)}, TypeError, "C-contiguous"),
        ({"queries": misaligned(4)}, TypeError, "aligned"),
        ({"queries": random_vectors(4, DIMS + 1)}, vindex.InvalidArgument, "9 dims"),
        ({"queries": GOOD * np.float32(np.nan)}, vindex.InvalidArgument, "row 0.*not finite"),
        ({"k": 0}, vindex.InvalidArgument, "k must be"),
        ({"queries": GOOD[:0], "k": 0}, vindex.InvalidArgument, "k must be"),
        ({"k": 2**63}, vindex.InvalidArgument, "overflows"),
        ({"k": 2**61}, vindex.InvalidArgument, "overflows"),
        ({"queries": GOOD[:0], "k": 2**63}, vindex.InvalidArgument, "overflows"),
        ({"k": -1}, TypeError, None),
        ({"threads": 0}, vindex.InvalidArgument, "threads"),
        ({"queries": GOOD[:0], "threads": 0}, vindex.InvalidArgument, "threads"),
    ],
)
def test_search_errors(kwargs, error, message):
    index = vindex.Index(DIMS, capacity=10)
    index.add(GOOD)
    with pytest.raises(error, match=message):
        index.search(**{"queries": GOOD, "k": 2, "ef": 10, **kwargs})


def test_threads_do_not_change_results():
    index = vindex.Index(DIMS, capacity=2000)
    index.add(random_vectors(2000))
    queries = random_vectors(500, seed=2)
    one = index.search(queries, k=10, ef=20, threads=1)
    four = index.search(queries, k=10, ef=20, threads=4)
    np.testing.assert_array_equal(one[0], four[0])
    np.testing.assert_array_equal(one[1], four[1])


def test_parallel_add_makes_every_id_findable():
    x = random_vectors(2000)
    index = vindex.Index(DIMS, capacity=2000)
    index.add(x, threads=4)
    ids, _ = index.search(x, k=1, ef=len(index), threads=4)
    np.testing.assert_array_equal(ids[:, 0], np.arange(2000))


def test_results_outlive_the_index():
    index = vindex.Index(DIMS, capacity=4)
    index.add(GOOD)
    ids, distances = index.search(GOOD, k=1, ef=4)
    del index
    gc.collect()
    np.testing.assert_array_equal(ids[:, 0], np.arange(4))
    np.testing.assert_allclose(distances[:, 0], 0)


def test_search_while_another_thread_adds():
    x = random_vectors(4000)
    index = vindex.Index(DIMS, capacity=4000)
    index.add(x[:100])
    writer = threading.Thread(target=lambda: index.add(x[100:], threads=2))
    writer.start()
    while True:
        ids, distances = index.search(x[:100], k=3, ef=50, threads=2)
        assert (ids < 4000).all() and np.isfinite(distances).all()
        if not writer.is_alive():
            break
    writer.join()
    assert len(index) == 4000


def assert_gil_released(call):
    """Runs `call` while another thread records the time; it must get to run during the call."""
    stamps = []
    stop = threading.Event()

    def tick():
        while not stop.is_set():
            stamps.append(time.perf_counter())
            time.sleep(0.001)

    ticker = threading.Thread(target=tick)
    ticker.start()
    try:
        start = time.perf_counter()
        call()
        end = time.perf_counter()
    finally:
        stop.set()
        ticker.join()
    # Well inside the call: not the moments around its start and end, when the GIL is held anyway.
    margin = (end - start) / 4
    assert end - start > 0.05, "the call is too short to tell"
    assert any(start + margin < s < end - margin for s in stamps)


def test_add_and_search_release_the_gil():
    x = random_vectors(20000, dims=32)
    index = vindex.Index(32, capacity=len(x))
    assert_gil_released(lambda: index.add(x))
    assert_gil_released(lambda: index.search(x, k=10, ef=100))


def test_remove():
    x = random_vectors(100)
    index = vindex.Index(DIMS, capacity=103)
    index.add(x)
    assert index.remove(np.array([3, 5, 3, 1000])) == 2  # 3 is there only once, 1000 never
    assert index.remove(np.array([5], np.uint64)) == 0
    assert index.remove(np.array([], np.int64)) == 0
    assert (len(index), index.removed) == (98, 2)
    ids, _ = index.search(x, k=98, ef=100)
    assert not np.isin(ids, [3, 5, vindex.NO_LABEL]).any()

    index.add(x[3:4], ids=np.array([3]))  # the id is free again
    assert index.search(x[3:4], k=1, ef=100)[0][0, 0] == 3
    index.add(x[:1])  # ids=None goes on after 100 vectors and the one just added
    assert index.remove(np.array([101])) == 1
    with pytest.raises(vindex.InvalidArgument, match="do not fit .102 of 103 used"):
        index.add(x[:2])


@pytest.mark.parametrize(
    "ids, error, message",
    [
        ([1, 2], TypeError, "ids.*np.asarray"),
        (None, TypeError, "ids"),
        (np.arange(2.0), TypeError, "got float64"),
        (np.arange(4).reshape(2, 2), TypeError, "1-D"),
        (np.array([1, -1]), vindex.InvalidArgument, "negative"),
    ],
)
def test_remove_errors(ids, error, message):
    index = vindex.Index(DIMS, capacity=4)
    index.add(random_vectors(4))
    with pytest.raises(error, match=message):
        index.remove(ids)
    assert len(index) == 4


def test_compacted(tmp_path):
    x = random_vectors(300)
    index = vindex.Index(DIMS, capacity=300)
    index.add(x)
    index.remove(np.arange(0, 300, 3))
    keep = np.flatnonzero(np.arange(300) % 3)
    fresh = vindex.Index(DIMS, capacity=300)
    fresh.add(x[keep], ids=keep)
    compact = index.compacted()
    assert (len(compact), compact.removed, index.removed) == (200, 0, 100)
    for got, want in zip(compact.search(x, k=10, ef=20), fresh.search(x, k=10, ef=20), strict=True):
        np.testing.assert_array_equal(got, want)
    assert len(index.compacted(threads=3)) == 200
    with pytest.raises(vindex.InvalidArgument, match="threads"):
        index.compacted(threads=0)

    index.save(tmp_path / "a.vidx")
    assert vindex.Index.load(tmp_path / "a.vidx").removed == 100
    mapped = vindex.Index.load(tmp_path / "a.vidx", mmap=True)
    np.testing.assert_array_equal(
        mapped.search(x, k=10, ef=300)[0], index.search(x, k=10, ef=300)[0]
    )
    for call in (lambda: mapped.remove(np.array([1])), mapped.compacted):
        with pytest.raises(vindex.InvalidArgument, match="read-only"):
            call()


def test_compacted_and_remove_release_the_gil():
    x = random_vectors(20000, dims=32)
    index = vindex.Index(32, capacity=len(x))
    index.add(x, threads=4)
    assert_gil_released(index.compacted)
    # The same ids over and over, so that the call takes long enough.
    assert_gil_released(lambda: index.remove(np.tile(np.arange(20000), 200)))


def test_save_and_load_release_the_gil(tmp_path):
    x = random_vectors(4000, dims=8192)  # about 130 MB, so that the calls take long enough
    index = vindex.Index(8192, capacity=len(x), M=2, ef_construction=1)
    index.add(x, threads=4)
    assert_gil_released(lambda: index.save(tmp_path / "a.vidx"))
    assert_gil_released(lambda: vindex.Index.load(tmp_path / "a.vidx"))


def test_add_does_not_copy_the_input():
    # A process of its own, because peak memory never goes down. NaN in row 0 stops add at once,
    # so only a copy of the input could grow the process by anything like its size.
    code = textwrap.dedent("""
        import pathlib
        import resource
        import sys
        import numpy as np
        import vindex

        def peak():  # bytes
            if sys.platform == "darwin":
                return resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
            # Not ru_maxrss: Linux carries the parent's peak into the child.
            status = pathlib.Path("/proc/self/status").read_text()
            return int(status.split("VmHWM:")[1].split()[0]) * 1024

        x = np.ones((50_000, 1024), np.float32)  # about 200 MB
        x[0, 0] = np.nan
        index = vindex.Index(1024, capacity=len(x))
        before = peak()
        try:
            index.add(x)
        except vindex.InvalidArgument:
            pass
        else:
            raise SystemExit("add accepted NaN")
        print(peak() - before, x.nbytes)
    """)
    out = subprocess.run([sys.executable, "-c", code], capture_output=True, text=True, check=True)
    grown, size = map(int, out.stdout.split())
    assert grown < size / 4


@pytest.mark.parametrize("mmap", [False, True])
@pytest.mark.parametrize("metric", ["l2", "ip", "cosine"])
def test_a_saved_index_gives_the_same_results(tmp_path, metric, mmap):
    index = vindex.Index(DIMS, metric, capacity=600, M=8)
    index.add(random_vectors(500), ids=np.arange(1000, 1500))
    index.save(tmp_path / "a.vidx")
    loaded = vindex.Index.load(tmp_path / "a.vidx", mmap=mmap)
    assert (len(loaded), loaded.dims, loaded.metric, loaded.capacity) == (500, DIMS, metric, 600)
    queries = random_vectors(50, seed=2)
    for a, b in zip(index.search(queries, 10, 50), loaded.search(queries, 10, 50), strict=True):
        np.testing.assert_array_equal(a, b)
    if mmap:
        with pytest.raises(vindex.InvalidArgument, match="read-only"):
            loaded.add(random_vectors(1, seed=3))
    else:
        loaded.add(random_vectors(1, seed=3))
        assert len(loaded) == 501


def test_paths_can_be_strings_and_are_replaced(tmp_path):
    path = str(tmp_path / "a.vidx")
    for n in (3, 5):
        index = vindex.Index(DIMS, capacity=10)
        index.add(random_vectors(n))
        index.save(path)
        assert len(vindex.Index.load(path)) == n
    assert [p.name for p in tmp_path.iterdir()] == ["a.vidx"]


def test_an_int8_file_can_be_searched():
    fixture = Path(__file__).parents[2] / "tests" / "data" / "index-v1-int8.vidx"
    for mmap in (False, True):
        index = vindex.Index.load(fixture, mmap=mmap)
        ids, distances = index.search(np.zeros((2, index.dims), np.float32), k=3, ef=20)
        assert (ids >= 1000).all() and np.isfinite(distances).all()
        with pytest.raises(vindex.InvalidArgument, match="read-only"):
            index.add(np.zeros((1, index.dims), np.float32), ids=np.array([1]))


@pytest.mark.parametrize("mmap", [False, True])
def test_load_errors_name_the_path(tmp_path, mmap):
    missing = tmp_path / "missing.vidx"
    with pytest.raises(OSError, match="missing.vidx") as error:
        vindex.Index.load(missing, mmap=mmap)
    assert error.type is vindex.IoError

    index = vindex.Index(DIMS, capacity=10)
    index.add(random_vectors(10))
    damaged = tmp_path / "damaged.vidx"
    index.save(damaged)
    data = bytearray(damaged.read_bytes())
    data[-1] ^= 1
    damaged.write_bytes(data)
    with pytest.raises(ValueError, match="damaged.vidx: section 'tags'") as error:
        vindex.Index.load(damaged, mmap=mmap)
    assert error.type is vindex.FormatError


def test_save_errors_are_os_errors(tmp_path):
    index = vindex.Index(DIMS, capacity=1)
    with pytest.raises(OSError, match="nowhere"):
        index.save(tmp_path / "nowhere" / "a.vidx")


def test_mmap_does_not_notice_damaged_vectors_but_load_does(tmp_path):
    index = vindex.Index(DIMS, capacity=10)
    index.add(random_vectors(10))
    path = tmp_path / "a.vidx"
    index.save(path)
    data = bytearray(path.read_bytes())
    data[4096:4100] = np.float32(np.nan).tobytes()  # the vectors follow the 4 KiB header
    path.write_bytes(data)
    with pytest.raises(vindex.FormatError):
        vindex.Index.load(path)
    mapped = vindex.Index.load(path, mmap=True)
    assert not np.isnan(mapped.search(random_vectors(1), 10, 10)[1]).any()
    with pytest.raises(vindex.FormatError, match="can't be saved"):
        mapped.save(tmp_path / "b.vidx")
    assert not (tmp_path / "b.vidx").exists()


def test_filtered_search_finds_the_nearest_matches():
    x = random_vectors(300)
    langs = ["en", "de", "fr"]
    tags = [
        {"lang": langs[i % 3], "year": np.int64(2020 + i % 4), "topic": ["all", i]}
        for i in range(300)
    ]
    index = vindex.Index(DIMS, capacity=300)
    index.add(x, threads=4, tags=tags)
    row = np.arange(300)
    for wanted, mask in [
        ({"lang": "en"}, row % 3 == 0),
        ({"lang": ["en", "fr"], "year": 2021}, (row % 3 != 1) & (row % 4 == 1)),
        ({"lang": ("de",), "topic": "all"}, row % 3 == 1),
        ({"topic": 7}, row == 7),
        ({"topic": "7"}, row < 0),
        ({"lang": []}, row < 0),
        ({"other": "en"}, row < 0),
        ({}, row >= 0),
    ]:
        ids, distances = index.search(x[:20], k=5, ef=300, threads=2, filter=wanted)
        matching = np.flatnonzero(mask)
        k = min(5, len(matching))
        exact = exact_distances("l2", x[matching], x[:20])
        want = matching[np.argsort(exact, axis=1)[:, :k]]
        np.testing.assert_array_equal(ids[:, :k], want)
        assert (ids[:, k:] == vindex.NO_LABEL).all()
        assert np.isinf(distances[:, k:]).all()


@pytest.mark.parametrize("mmap", [False, True])
def test_filters_give_the_same_results_as_in_cpp(mmap):
    # The same file, filter and results as Version2Fixture in tests/save_robustness_test.cpp.
    path = Path(__file__).parents[2] / "tests" / "data" / "index-v2-f32.vidx"
    index = vindex.Index.load(path, mmap=mmap)
    ids, _ = index.search(np.zeros((1, 6), np.float32), k=5, ef=50, filter={"third": 1})
    assert ids[0].tolist() == [1013, 1007, 1016, 1019, 1022]


def test_tags_survive_save_and_compaction(tmp_path):
    x = random_vectors(50)
    index = vindex.Index(DIMS, capacity=50)
    index.add(x, tags=[{"odd": i % 2} for i in range(50)])
    index.remove(np.array([1, 2]))
    index.save(tmp_path / "a.vidx")
    for other in (index.compacted(), vindex.Index.load(tmp_path / "a.vidx")):
        ids, _ = other.search(x[:1], k=50, ef=50, filter={"odd": 1})
        assert sorted(ids[0][:24]) == list(range(3, 50, 2))
        assert ids[0][24] == vindex.NO_LABEL


@pytest.mark.parametrize(
    "tags, error, message",
    [
        ({"a": 1}, TypeError, "tags: expected a list with one dict per vector, got dict"),
        ([{}], vindex.InvalidArgument, "tags: 1 dicts for 2 vectors"),
        ([{}, None], TypeError, r"tags\[1\]: expected a dict, got NoneType"),
        ([{}, {1: "a"}], TypeError, r"tags\[1\]: keys must be str, got int"),
        ([{"a": 1.5}, {}], TypeError, r"tags\[0\]\['a'\]: expected a str.* got float"),
        ([{"a": True}, {}], TypeError, r"tags\[0\]\['a'\].* got bool"),
        ([{"a": [1, None]}, {}], TypeError, r"tags\[0\]\['a'\].* got NoneType"),
        ([{"a": -1}, {}], vindex.InvalidArgument, r"tags\[0\]\['a'\].*from 0 to"),
        ([{"a": 2**64}, {}], vindex.InvalidArgument, r"tags\[0\]\['a'\].*from 0 to"),
        ([{"a": "\ud800"}, {}], UnicodeEncodeError, "surrogates"),
    ],
)
def test_bad_tags_are_rejected_before_anything_is_added(tags, error, message):
    index = vindex.Index(DIMS, capacity=10)
    with pytest.raises(error, match=message):
        index.add(random_vectors(2), tags=tags)
    assert len(index) == 0


def test_tags_that_change_while_they_are_read():
    class Shrinks:
        def __index__(self):
            tags.clear()
            return 1

    tags = [{"a": Shrinks()}, {}, {}]
    index = vindex.Index(DIMS, capacity=10)
    with pytest.raises(vindex.InvalidArgument, match="tags: changed while they were read"):
        index.add(random_vectors(3), tags=tags)
    assert len(index) == 0


@pytest.mark.parametrize(
    "wanted, message",
    [
        ("lang", "filter: expected a dict, got str"),
        ({"a": 1.5}, r"filter\['a'\].* got float"),
        ({"a": {"b": 1}}, r"filter\['a'\].* got dict"),
    ],
)
def test_bad_filters_are_type_errors(wanted, message):
    index = vindex.Index(DIMS, capacity=10)
    with pytest.raises(TypeError, match=message):
        index.search(random_vectors(1), k=1, ef=1, filter=wanted)
