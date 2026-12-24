# M7: what was built (int8 quantization, exact re-rank)

Branch `task/M7-quantization` · task file `docs/tasks/M7.md` · ADRs 0004 (new), 0002 and 0003 (one line each) · status: **code done, measurements pending** (not pushed, no CI run yet)

## The pieces
| Piece | Where | What it does |
|---|---|---|
| int8 kernels | `src/distance/` | L2² and dot with an int32 result: scalar, NEON, AVX2; the AVX-512 table reuses AVX2's |
| Quantizer | `src/quant/scalar_quantizer.*` | One global scale; min..max for L2, largest magnitude for inner product and cosine |
| Search over codes | `src/graph/hnsw.hpp` | The read path is generic over the row type; building stays f32 |
| Mapped f32 rows | `src/persist/mapped_rows.*` | Writes the rows to a new file, maps it read-only, unlinks it |
| Index API | `include/vindex/index.hpp` | `quantize(path)`, `rerank_k` overloads, `memory()`, `SearchStats::rerank_distances` |
| Bench | `vindex-bench --quant int8 --rerank-k` | f32 and int8 sweeps on one graph, with memory samples; CI smoke step |

## Acceptance criteria
| Criterion (`docs/tasks/M7.md`) | How it is met |
|---|---|
| ADR 0004 accepted, SPEC §6.3 updated first | commit de20b6d |
| int8 kernels equal scalar exactly; no overflow at 33,286 dims; no read past the end | `KernelTest.Int8*` |
| int8 tests on AVX2, NEON, AVX-512; symbol check | NEON and AVX2 ran locally; **AVX-512 and the symbol check need CI** |
| Round-trip error at most half a step | `ScalarQuantizerProperty.RoundTripErrorIsAtMostHalfAStep` |
| Code search with `ef >= size` equals brute force over codes | `CodeSearch.ExhaustiveEfEqualsBruteForceOverCodes`, `QuantizedIndex.SearchWithoutRerank*` |
| f32 unchanged | graph digest and recall 0.969 in `RecallHnswSiftsmall`; callgrind gate on Linux arm64 within 5% |
| Full re-rank equals exact search | `QuantizedIndex.FullRerankEqualsTheF32ExhaustiveSearch` |
| siftsmall, `rerank_k = 50` within 0.005 of f32 | `RecallHnswSiftsmall.RecallAt10AtLeast095` |
| No f32 on the heap after quantize; byte counts | `Quantize.ReportsMemoryByComponent` |
| A failed quantize leaves the index unchanged | `Quantize.AFailedWriteLeavesTheIndexUsable` (bad path, short write); out of memory is covered by the order of steps only, **not tested** |
| Concurrent searches, TSan | `ConcurrentSearch.QuantizedSearches*`, `make test-tsan` |
| SIFT1M §12.3 table, "4×" wording, equal-recall QPS | **pending** the SIFT1M run ([results.md](results.md)) |
| `make lint` and `make test` pass in CI | pass locally; **CI needs a push** |
