# M8b implementation plan: mapped open, Python save/load, start-up measurements

Status: approved 2026-12-24.

## Context
M8a (PR #21, merged) saves and loads an index, but `load()` reads and checks the whole file and copies the f32 rows to the heap. For SIFT1M the f32 rows are 512 MB of about 663 MB (f32 file, calculated). M8b adds `Index::open_mmap`, which leaves those rows in the file, gives Python `save` and `load`, and measures what the mapping gains.

Task: `docs/tasks/M8.md`, M8b part. Design: ADR 0007 (accepted), "Loading" table. The file format doesn't change: version 1 is frozen.

Branch: new `task/M8b-mapped-open` from `origin/main`, in this worktree. The old branch stays. The first commit adds this plan as `docs/tasks/M8b-plan.md` and corrects the docs that still call PR #21 open.

## Choices the ADR leaves open (please review)
| Point | Choice | Why |
|---|---|---|
| **Saving a mapped index whose rows are damaged** | `save()` compares the rows' CRC with the one in the opened file; on a mismatch it throws `FormatError` and the target is unchanged | Otherwise it would write a fresh, correct CRC over damaged rows, and `load()` would accept them from then on |
| How the search reads mapped rows | The search templates take any row type, not only `Matrix<T>`. Mapped rows are a small inline view (span, stride, dims) | No virtual call, and the code for `Matrix` stays the same |
| Where NaN becomes +infinity | In `dist_to`, only for the mapped view, and in the int8 re-rank | Heap searches pay nothing. Re-ranking sorts, and a NaN there is undefined behaviour |
| Python errors | New `vindex.IoError(OSError)` and `vindex.FormatError(ValueError)` | Matches `InvalidArgument(ValueError)`. A missing file is an `OSError` with the path in its message, but not `FileNotFoundError` |
| How start-up is timed | Each sample is a new `vindex-bench` process; a script runs them and writes one results file | A second open in one process would find a warm cache and heap |
| Proof that a run was cold | Each sample records its major page faults and blocks read | "I ran purge" isn't evidence |

## Interfaces
```cpp
// include/vindex/index.hpp
[[nodiscard]] static Index open_mmap(const std::filesystem::path&);  // IoError, FormatError, bad_alloc

// src/persist/mapped_rows.hpp
struct RowView { std::span<const float> data; std::size_t stride, dims; std::span<const float> row(std::size_t) const; };
RowView MappedRows::view() const noexcept;

// src/persist/index_file.hpp
enum class RowCheck { full, skip };            // skip: not the f32 rows' CRC or values
explicit IndexFile(const path&, RowCheck = RowCheck::full);
struct IndexImage { /* + */ std::optional<std::uint32_t> rows_crc; };  // what the rows must still hash to
```
```python
index.save(path)                               # str or os.PathLike; GIL released
vindex.Index.load(path, mmap=False)            # GIL released
```
```
vindex-bench --algorithm hnsw --save-index DIR            # writes DIR/f32.vidx, and DIR/int8.vidx with --quant int8
vindex-bench --algorithm hnsw --open-index FILE --open-mode load|mmap   # opens instead of building
```

## Files
- **Library:** `src/graph/hnsw.hpp` and `src/graph/policies.hpp` (row type; only `NoPrefetch` needs it), `src/persist/{mapped_rows,index_file}.*`, `src/index_core.hpp` (new `mapped_` member; `check_writable`, `quantize`, `save`, `memory`, search), `src/index.cpp`, `include/vindex/index.hpp`.
- **Python:** `python/src/bindings.cpp`, `python/vindex/__init__.py`, `python/tests/test_index.py`.
- **Bench:** `tools/bench_{args,run}.*`, new `bench/startup.py`, `bench/schema.py` (kind `startup`, optional run fields `saved` and `open`), `bench/SCHEMA.md`, and their tests.
- **Tests:** `tests/save_load_test.cpp`, `tests/save_robustness_test.cpp`, `tests/recall_hnsw_siftsmall_test.cpp`, `fuzz/load_index.cpp`.
- **Reused:** `index_diff`, `small_integers`, `read_bytes`, `write_bytes` (`tests/index_files.hpp`), `restamp` (`fuzz/restamp.hpp`), `sweep_points` (`tools/bench_run.cpp`), `envinfo.write_results` and `datasets` (`bench/`), the CRC in `SectionWriter`.

## Steps
Each ends with lint and `make test-fast` passing, then a commit.

1. **Row type in the graph.** No behaviour change. Check: siftsmall digest and ids unchanged, and the callgrind gate in a Linux container before going on.
2. **`open_mmap()`** for f32 and int8. Tests:
   - equal to `load()` for every metric and encoding (`index_diff`, `search_with_stats`), also on an empty index, an index with a gap, and siftsmall;
   - `memory()`: no f32 bytes on the heap, all of them mapped;
   - `add`, `add_batch` and `quantize` throw `InvalidArgument`, and the index still works;
   - a flipped byte anywhere **except the f32 rows** makes it throw;
   - NaN, infinities and huge values in the f32 rows: `load()` throws, `open_mmap()` succeeds, and searches and re-ranking run clean under ASan and UBSan;
   - still correct after another `save()` replaces its file, and after its own save to the same path;
   - its own save gives identical bytes; with a damaged row it throws and leaves the target unchanged;
   - concurrent searches on a mapped index, under TSan.
3. **Fuzzing.** The target also calls `open_mmap()` on every input and searches it. Local 10-minute run in a container.
4. **Python.** Round trip for `mmap=False` and `True`; `str` and `Path`; missing file, corrupt file, read-only errors; another thread runs during a save.
5. **Bench.** `--save-index`, `--open-index`, `--open-mode`, and `startup.py`. Per sample: seconds to open, to the first result, for the first 1,000 queries, page faults, then one normal `ef` point, which shows steady speed and recall. Tested on siftsmall in a temporary directory, never in `bench/results/`.
6. **Measure SIFT1M (you run this; I'll ask first).** See below.
7. **Wrap.** API docs, README Python example, SPEC §12.3, one line in ADR 0007 on saving a mapped index, `docs/progress/M8-persistence/`, `PROGRESS.md`, `reviewer` subagent, merge `origin/main`, full checks.

## The SIFT1M run
`uv run python startup.py --dataset sift1m` in `bench/`:
- builds once (196 s in the M7 run), saves both files to a temporary directory (about 1.45 GB, calculated; 220 GB free) and deletes them at the end;
- then f32 and int8 × load and mmap × cold and warm × 3 samples = 24 short processes;
- empties the cache with `sudo -n purge` before each cold sample. You type `sudo -v` first; the script never handles a password;
- writes one file in `bench/results/`, which the table in `results.md` cites.

It needs a quiet Mac and the other sessions paused. The numbers are indicative, not citable.

## Risks and early checks
| Risk | Check |
|---|---|
| The template change slows heap search | Step 1 stands alone, with the callgrind gate (limit +5%) right after it |
| Mapped search is slower even when warm (more TLB misses) | Reported by the steady-speed point; not a goal to fix here |
| "Milliseconds" doesn't hold: about 151 MB is still read and checked | Report what is measured. Mapping the links would be a new task |
| A fast open hides slow first queries | First result and first 1,000 queries are timed separately |
| `purge` doesn't evict everything | Page faults per sample show it |
| Truncating a mapped file kills the process (`SIGBUS`) | Known limit, documented; not testable as an exception |

## Out of scope
Mapping links or codes, adding to a mapped index, `quantize()` and `rerank_k` in Python (Python searches an int8 file without re-ranking), any format change.

## Verification
1. `make lint && make test`, then `make test-tsan`.
2. Linux container: gcc with ASan and UBSan (with CI's ASan option for ARM gcc), the callgrind gate, the 10-minute fuzz run.
3. Walk the M8b criteria in `docs/tasks/M8.md`, naming the test for each.
4. `reviewer` subagent on the diff; fix blocking findings.
5. You push and open the PR; CI-dependent criteria are ticked after that.

No paid runs and no new dependencies.
