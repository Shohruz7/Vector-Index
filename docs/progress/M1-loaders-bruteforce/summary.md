# M1: what was built

Branch `task/M1-loaders-bruteforce` · task file `docs/tasks/M1.md` · status: **done; PR #1, CI green**

## Library (`vindex`, C++20)
| Piece | Where | Notes |
|---|---|---|
| Error types | `include/vindex/error.hpp` | `Error` → `IoError`, `FormatError`, `InvalidArgument` (ADR 0011, accepted) |
| Aligned matrix | `include/vindex/matrix.hpp`, `src/storage/aligned_alloc.cpp` | owning, move-only, rows padded to 64 B, zero-filled; `row(i)` → `std::span` |
| Metrics | `include/vindex/metric.hpp`, `src/data/metric.cpp` | `l2` (squared), `inner_product` (−dot), `cosine` (1 − dot on normalised) |
| Scalar kernels | `src/distance/{distance.hpp,scalar.cpp}` | `l2_sq`, `dot`, `normalize`; 8 accumulators |
| Loaders | `include/vindex/data.hpp`, `src/data/vecs.cpp` | `.fvecs` / `.ivecs`; every row's dim checked; typed, located errors |
| HDF5 | `src/data/hdf5.cpp` | switch only (`VINDEX_HDF5`, off); throws a clear error |
| Brute force | `include/vindex/brute_force.hpp`, `src/data/brute_force.cpp` | exact k-NN, (distance, id) order, `std::jthread` per query chunk |
| Recall | `include/vindex/recall.hpp`, `src/data/recall.cpp` | mean \|top-k ∩ GT top-k\| / k |

## Tools, scripts, harness
- `vindex-bench` (`tools/`): `--dataset --threads --k --runs --warmup --max-queries --out`. QPS comes from a batch pass; latency (single thread) from a separate per-query pass, the same method as the hnswlib harness. Writes `bench/results/bruteforce-<ds>-t<threads>-<date>-<sha>.json` and never overwrites.
- `scripts/fetch_data.sh` + `scripts/checksums.txt`: siftsmall, SIFT1M (TEXMEX FTP) and GloVe-100 (ann-benchmarks), with pinned sha256 and idempotent re-runs.
- `bench/`: `run.py` (entry point), `run_hnswlib.py`, `datasets.py`, `envinfo.py`, `schema.py` + `SCHEMA.md`, `verify_ground_truth.py`, pytest suite.
- CI (`.github/workflows/ci.yml`): fetches and caches siftsmall, sets `VINDEX_REQUIRE_DATA=1`, and runs `pytest` for the harness.

## Tests
- C++: 70 tests (GoogleTest + RapidCheck), run under ASan+UBSan, Release and TSan:
  - matrix
  - distance properties (dims 1..1024 vs. a double reference)
  - loaders (truncated, wrong dim, missing, empty, negative id, huge dim)
  - brute force (hand-made points, ties, NaN, MT == ST for 1–64 threads)
  - recall edge cases
  - siftsmall recall == 1.0
  - CLI parsing and results document
- Python: 24 pytest tests: readers, schema, hnswlib run, plus every file in `bench/results/` validated against the schema.

## Acceptance criteria
| Criterion | Status | Evidence |
|---|---|---|
| `make lint && make test` pass locally | ✅ | also `make test-tsan` |
| …and on both CI runners | ✅ | PR #1: all 7 jobs green (x86 + ARM × gcc/clang, TSan, lint, harness); siftsmall fetched from TEXMEX in CI |
| siftsmall brute-force recall@10 == 1.0 | ✅ | `RecallSiftsmall.BruteForceRecallAt10IsExactlyOne` |
| Loaders reject bad files cleanly | ✅ | `LoaderTest.*` under ASan/UBSan |
| Distances within relative 1e-5 of double | ✅ | `DistanceProperty.*` (dot/cosine bound is relative to Σ\|aᵢbᵢ\|, see decisions) |
| MT brute force == ST, also under TSan | ✅ | `BruteForce.MultiThreadedMatchesSingleThreadedExactly` |
| hnswlib siftsmall baseline JSON | ✅ | see `results.md` |
| SIFT1M brute-force ST + MT QPS (Release) | ✅ | see `results.md` |

## How to reproduce
```
make data                                          # ~620 MB, checksummed
make test && make test-tsan
make release && build/release/vindex-bench --dataset sift1m --threads 1
cd bench && uv run python run.py --library hnswlib --dataset siftsmall
cd bench && uv run python verify_ground_truth.py --dataset sift1m
```
