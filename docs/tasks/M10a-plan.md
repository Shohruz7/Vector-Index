# M10a: implementation plan

Status: accepted 2026-12-23 (self-approved under the human's standing approval, see [decisions](../progress/M10-python-bindings/decisions.md)).

Task: [M10.md](M10.md), M10a part. Decisions: [ADR 0013](../adr/0013-python-bindings.md). Written so a new session can implement it from the repo alone. If something here turns out to be wrong, stop and say so.

## Files

| File | Role |
|---|---|
| `python/pyproject.toml`, `python/uv.lock` | Package `vindex` (scikit-build-core, Python ≥ 3.12, `wheel.py-api = "cp312"`), dev tools, ruff and pytest settings |
| `python/CMakeLists.txt` | Includes the repo root, builds the extension `_vindex` and its type stub |
| `python/src/parallel_for.hpp` | The worker loop. No Python in it, so GoogleTest can run it under TSan |
| `python/src/bindings.cpp` | Input checks, `add`, `search`, errors, module definition |
| `python/vindex/__init__.py`, `py.typed` | Re-exports `Index`, `InvalidArgument`, `NO_LABEL`, `__version__` |
| `python/tests/test_index.py` | API, errors, threads, GIL, lifetime, copy check |
| `python/tests/test_siftsmall.py` | Same results as `vindex-bench` |
| `tests/parallel_for_test.cpp` | Worker loop tests, in the ASan and TSan builds |
| `CMakeLists.txt` | Two small edits: the new test file and its include path |
| `Makefile` | `py`, `test-py`; `test`, `lint` and `fmt` also cover `python/` |
| `.github/workflows/ci.yml` | New `python` job |
| `AGENTS.md` | Command table: `make py`, `make test-py` |

Nothing in `src/` or `include/` changes.

## Interfaces

```cpp
// python/src/parallel_for.hpp
// Calls work(i) once for each i in [0, n), from min(threads, n) threads including the caller.
// After the first exception no new i is started; it is rethrown here after every thread joins.
template <class Work> void parallel_for(std::size_t n, std::size_t threads, const Work& work);

// python/src/bindings.cpp
using AnyArray = nb::ndarray<nb::ro>;   // no dtype: nanobind would copy to make it fit
template <class T> struct ArrayView { std::span<const T> data; std::size_t rows, cols; };
// The one place a raw pointer becomes a span (SAFETY comment). TypeError unless: dtype is T, CPU,
// ndim matches, C-contiguous, aligned for T.
template <class T> ArrayView<T> view(const AnyArray& a, std::size_t ndim, const char* name);
```

```python
class Index:
    def __init__(self, dims: int, metric: str = "l2", *, capacity: int, M: int = 16,
                 ef_construction: int = 200, seed: int = 100) -> None: ...
    def add(self, vectors, ids=None, threads: int = 1) -> None: ...
    def search(self, queries, k: int, ef: int, threads: int = 1) -> tuple[NDArray, NDArray]: ...
    def __len__(self) -> int: ...
    dims: int; metric: str; capacity: int      # read-only
```

## Details that are easy to get wrong
1. **Contiguity:** ignore the stride of any axis of length 1, and accept any strides when the array is empty.
2. **Alignment:** `np.frombuffer(..., offset=1)` gives contiguous but misaligned float32. Reading it is undefined behaviour, so it is a `TypeError`. Test the address with `std::bit_cast<std::uintptr_t>`, not `reinterpret_cast`.
3. **`n × k` overflow:** check it before allocating. A wrapped product would allocate a small buffer and write past it.
4. **`k = 0` and `threads = 0`:** check them up front, so they also fail when the batch is empty.
5. **ids:** int64 or uint64; copy into a `std::vector<std::uint64_t>` while checking for negatives.
6. **Result arrays:** allocate a `std::vector<T>(n * k, padding)`, which also does the padding. Create the capsule from the `unique_ptr`'s pointer, then `release()` it. The capsule's deleter puts it back in a `unique_ptr`.
7. **Row numbers:** catch `InvalidArgument` in the worker and rethrow it with `row {i}: ` in front.
8. **GIL:** `nb::gil_scoped_release` goes in a block that holds only the `parallel_for` call. Nothing inside may touch an `nb::` object.
9. **Docstrings** must cover: partial adds and how to retry, not writing to the input during a call, `ids=None` colliding with chosen ids, padding, and Ctrl-C.

## Steps
Each step ends with `make lint && make test-fast` passing, `make test-py` once it exists, and a commit.

1. **Skeleton.** `pyproject.toml`, `CMakeLists.txt`, a module with only `__version__` and `NO_LABEL`, and `make py`. This settles the build risks before any real code.
   - `python/CMakeLists.txt`: set C++20, `CMAKE_EXPORT_COMPILE_COMMANDS`, `CMAKE_POSITION_INDEPENDENT_CODE ON` and `VINDEX_BUILD_TESTS OFF`, then `add_subdirectory(.. vindex-root)`. The root's own settings don't reach the extension, so they must be repeated here. The extension target is `_vindex`, because `vindex` is the library. Link `vindex` and `vindex_options`.
   - scikit-build-core: `build-dir = "../build/python"`, and `build.targets` limited to the extension and its stub, so `vindex-bench` isn't built.
   - Build without isolation (`[tool.uv] no-build-isolation-package = ["vindex"]`). Otherwise nanobind's headers sit in a temporary folder and clang-tidy can't find them later. `make py` runs `uv sync --no-install-project`, then `uv sync --reinstall-package vindex`, because uv doesn't notice changes in `../src`.
   - Pin nanobind and scikit-build-core exactly, like `cmake/Dependencies.cmake`.
   - The stub step imports the module, which fails in a sanitizer build without a preload. Skip it when `VINDEX_SANITIZE` is set.
2. **Lint.** Add `python/src` to clang-format, run clang-tidy on it with `-p build/python`, and run ruff in `python/`. Keep these files out of `SOURCES`: `make tidy` uses `build/dev`, which doesn't know them.
3. **`parallel_for`** with its GoogleTest file, written first. Also run `make test-tsan`.
4. **`Index`: constructor, properties, input checks, `add`, errors**, with tests.
5. **`search`**, with tests.
6. **siftsmall test.** Runs `build/release/vindex-bench --algorithm hnsw --ids-dir <tmp> --out <tmp file>`, so nothing lands in `bench/results/`. Load the data with `bench/datasets.py` (pytest `pythonpath`); it needs only NumPy for siftsmall. `make test-py` depends on `release`. Skips without data or binary, unless `VINDEX_REQUIRE_DATA=1`.
7. **CI and docs.** The `python` job runs `make test-py` on `ubuntu-latest` and `ubuntu-24.04-arm` with `VINDEX_REQUIRE_DATA=1`. A third entry builds with `SKBUILD_CMAKE_DEFINE="VINDEX_SANITIZE=address,undefined"` and runs pytest with `libasan` preloaded and `detect_leaks=0`. Update the table in `AGENTS.md`.
8. **Verify and wrap.** `make lint && make test && make test-tsan`, the `reviewer` subagent, then the criteria one by one. Write-ups go in `docs/progress/M10-python-bindings/`; `PROGRESS.md` stays untouched.

## Tests

| Criterion | Test |
|---|---|
| Same as `vindex-bench` | ids equal at several `ef` on siftsmall; distances against NumPy (see the last section) |
| `threads` doesn't change results | 1 and 4 threads give equal arrays |
| Parallel `add` | every id finds itself with `ef = len(index)` |
| GIL released | a second thread records timestamps; some must fall well inside the `add` and `search` calls |
| No copy | in a subprocess: about 200 MB of vectors with NaN in row 0. `add` fails at once, and peak memory must have grown by far less than the array |
| Errors | one parametrised test: exception type and message for each bad input in the task file, plus misaligned, big-endian and `n × k` overflow |
| Partial add | a NaN row in the middle, 1 and 4 threads: one error naming the row, rows already added are searchable, and the documented retry completes the batch |
| Lifetime | results are still readable after `del index` and a garbage collection |
| Metrics | l2, ip and cosine against a NumPy brute-force search |
| Mixed use | Python threads search while another adds |
| Version | `vindex.__version__` equals the installed package's version |

`tests/parallel_for_test.cpp`: every index runs exactly once; `n = 0`; more threads than work; an exception is rethrown once and stops new work.

## Risks, and when we find out

| Risk | Checked in |
|---|---|
| nanobind's size optimisation (`-Os`) reaches our library | Step 1: `build/python/compile_commands.json` must have no `-Os` for files in `src/` |
| Our `-Werror` or clang-tidy trips on nanobind's headers | Steps 1 and 2: they must be system headers. Never relax the project's checks |
| The stable-ABI setting is silently ignored | Step 1: the built file must end in `.abi3.so` |
| ASan and Python don't work together in CI | Step 7. Can't be tested on the Mac, so expect a few CI rounds |
| Conflicts with M7 in `CMakeLists.txt` | Two small edits; merge `origin/main` before the PR |

The Stop hook runs only `make test-fast`, which doesn't cover the Python tests. Run `make test-py` by hand.

## Change to one criterion (accepted 2026-12-23)
The task asks for the same ids **and distances** as `vindex-bench`, but `vindex-bench` writes only ids. Instead: compare ids exactly, and compare distances with exact NumPy values to a relative 1e-5. That still catches wrong, shifted or mispaired distances, without changing a C++ tool.
