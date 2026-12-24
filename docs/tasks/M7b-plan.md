# M7b implementation plan: `quantize()`, re-rank, mapped f32 rows, memory report, bench option

Status: approved 2026-12-23 by the agent under the human's standing approval (drafted on Opus).

Builds on M7a ([plan](M7a-plan.md)). Every step ends with lint and tests passing, then a commit. No benchmark runs.

## Decisions
| Open point | Choice | Why |
|---|---|---|
| Shape of `rerank_k` | New overloads with a 4th argument, no default | Existing member signatures stay intact for M10 |
| 3-argument search on a quantized index | Same as `rerank_k = 0` | ADR 0004: 0 means none |
| Memory report | `Index::memory()` gives bytes per component; process memory is read in `tools/bench_env` | RSS belongs to the process |
| Scratch file rows | Same padded stride as `Matrix` | One contiguous write |
| File creation | `O_CREAT|O_EXCL`, mode 0600: the path must not exist | Never overwrites a file, never follows a symlink |
| `fsync` before mapping | Yes | Late write errors surface while we can still throw |
| Re-rank row source | Mapped rows only | Re-rank on an f32 index throws, so no abstraction is needed |
| Re-rank counter | Separate `SearchStats::rerank_distances` | `distance_computations` keeps its meaning |
| `quantize()` locking | `writer_gate_` exclusively; no searches may run | Cheap guard against writers |
| Bench scratch file | `<results directory>/vindex-f32-<pid>.tmp` | Writable already; `/tmp` may be RAM |
| `--rerank-k` default | `0` | Any other default is invalid for some `--k` |

## Interfaces
```cpp
// include/vindex/index.hpp
struct SearchStats { /* ... */ std::size_t rerank_distances = 0; };
struct IndexMemory { std::size_t f32_heap_bytes, f32_file_bytes, code_bytes, link_bytes; };
void Index::quantize(const std::filesystem::path& path);
bool Index::quantized() const noexcept;
IndexMemory Index::memory() const noexcept;
// + search(query|queries, k, ef, rerank_k) and search_with_stats(query, k, ef, rerank_k)

// src/persist/mapped_rows.hpp
class MappedRows {  // spill(path, rows, count), row(i), rows(), size_bytes()
};
void persist::detail::write_all(int fd, std::span<const std::byte>, const path&, WriteFn);
```
- `quantize()` throws `InvalidArgument` (empty, already quantized, over 33,286 dims), `IoError` or `std::bad_alloc`; on any of them the index is unchanged. `add` and `add_batch` throw afterwards (an empty batch stays a no-op).
- **Order inside `quantize()`:** lock; reject; train on `next_id_` rows; allocate and encode the codes; `spill` (the last step that can throw); then commit with `noexcept` moves and free the f32 matrix.
- **Search on codes:** check arguments; normalise (cosine); encode the query; graph search for `max(k, rerank_k)`; with `rerank_k = 0` convert with `to_metric`, else recompute in f32 from the mapped rows, sort by (distance, id) and cut to `k`.
- **Argument check order:** `k == 0`; `0 < rerank_k < k`; `rerank_k != 0` on an f32 index. Also checked for an empty query batch.

## Steps
1. **`feat(persist)`**: `MappedRows` with RAII closer, unlink-on-failure guard (never unlink if `open` failed), 1 GiB write chunks, `errno` saved before cleanup.
   Tests: rows equal originals (dims 1, 16, 17, 100); file gone afterwards; move; missing directory, directory as path, existing file (its bytes unchanged); fake writer (partial, EINTR, 0, ENOSPC); `RLIMIT_FSIZE` failure leaves no file.
2. **`feat(index)`**: `quantize`, `quantized`, `memory`, read-only check, search with `rerank_k = 0`. `SpyGraph` in `hnsw_stats_test.cpp` needs int8 forwarding overloads.
   Tests: ids equal brute force over codes for `ef >= size()`; `memory()` byte counts exact (dims 100: 448 and 128 B per row); every failure path leaves searches bitwise identical and a retry works; `add` after quantize throws.
3. **`feat(index)`**: re-rank.
   Tests: `rerank_k = ef = size()` equals the f32 exhaustive results bitwise, all metrics; argument validation on all three search forms; `rerank_distances`; concurrent searches (run TSan); siftsmall recall@10 with `rerank_k = 50` within 0.005 of f32 at ef 64 and 128 (**stop and report if it fails**). ADR 0003 gets one line.
4. **`feat(bench)`**: `--quant int8`, `--rerank-k` (needs `--quant`; each value 0 or >= k; no repeats).
   - `process_memory()`: Linux `/proc/self/status`; macOS `task_info` (no `reinterpret_cast` in `tools/`); unreadable is `null`.
   - Free the loader's `base` copy after the build (only with `--quant`), so it doesn't hide the saving.
   - Order: build, f32 sweep, memory, `quantize()`, memory, int8 sweeps, memory.
   - New document keys only with `--quant int8`: `config.quant`, `config.rerank_k`, `quantize_seconds`, `memory`, per-point `quant`/`rerank_k`/`rerank_distances`; name suffix `-int8`; ids `ids_int8-rr<r>_ef<ef>.npy`. `schema.py` and `SCHEMA.md` updated.
   - CI smoke step on siftsmall (functional only; timings discarded).
5. **`docs(m7)`**: `docs/benchmarks.md`, progress folder (SIFT1M table marked pending), review, merge `origin/main`, rerun.

## Pitfalls
- macOS `write()` fails above `INT_MAX` bytes, hence chunking.
- `mmap` rejects length 0: check the empty index first.
- Re-rank with the normalised query for cosine.
- A crash between create and unlink leaves the file; the next run on that path fails with "File exists" (intended).
- A disk read error during re-rank is `SIGBUS`, not an exception: document it.
- `label_to_id_` stays allocated, so RSS falls by less than the vector bytes suggest.
