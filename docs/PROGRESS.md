# Progress: Vector-Index

**Current task:** M3a done on `task/M3-comparison-harness` (PR pending). Next: M3b, the SIFT1M run (about 4–7 h; ask first). Task: [`tasks/M3.md`](tasks/M3.md).
Details per milestone: [`docs/progress/`](progress/README.md).

## Done
- Starter kit (agent setup, SPEC, CI, C++20/CMake scaffold)
- **M1** (2026-12-08): loaders, scalar distances, brute force, recall@k, `vindex-bench` JSON, `fetch_data.sh`, hnswlib harness. See [`progress/M1-loaders-bruteforce/`](progress/M1-loaders-bruteforce/summary.md).
- **M2** (2026-12-09, PRs #3 and #4 merged): single-thread HNSW with flat layer 0, generation visited set and a guaranteed strongly connected layer 0. siftsmall recall@10 0.969 at ef = 16. The ablation variants (nested store, bitset and hash-set visited) are proven identical. See [`progress/M2-hnsw/`](progress/M2-hnsw/summary.md).
- **M3a** (2026-12-10): the comparison harness. `sweep.py` runs vindex, hnswlib (shipped and portable) and FAISS over a grid in one resumable, headless session (the command M12 will run on AWS); `analyze.py` gives QPS at recall 0.95 and decides citability from every run's provenance. Smoke-tested end to end on siftsmall, in CI on every PR. See [`progress/M3-comparison-harness/`](progress/M3-comparison-harness/summary.md).

## Next
1. Push `task/M3-comparison-harness`; open the PR; CI must be green (it now runs the smoke sweep).
2. **M3b**: `make data` (SIFT1M), then `uv run python bench/sweep.py --grid bench/grids/sift1m-full.json --dataset sift1m` overnight on AC power under `caffeinate`, then `analyze.py --plots docs/img` and the write-up. Ask first: about 4–7 h.
3. M3b answers M2's open questions (parent fallbacks at 1M; recall vs hnswlib at equal parameters).

**Tier cut line:** Tier 1 (M1–M7) is everything the resume bullet needs. See SPEC §14.

## Decisions log
| Date | Decision | ADR |
|---|---|---|
| 2026-12-08 | Exceptions at the API boundary; `noexcept` + `assert` in hot kernels | [0011](adr/0011-cpp-conventions.md) (accepted 2026-12-09) |
| 2026-12-08 | nlohmann/json (tools only), RapidCheck for property tests | — ([M1 decisions](progress/M1-loaders-bruteforce/decisions.md)) |
| 2026-12-08 | dot/cosine tolerance relative to Σ\|aᵢbᵢ\|; brute-force ties broken by smaller id | — |
| 2026-12-09 | M3 reports hnswlib both as shipped (`-march=native`) and rebuilt portable (`HNSWLIB_NO_NATIVE=1`) | [0010](adr/0010-benchmark-methodology.md) (accepted) |
| 2026-12-09 | Milestones reordered: optimised layout + visited set built in M2; M4 measures the kept variants | [0001](adr/0001-graph-memory-layout.md) (accepted) |
| 2026-12-09 | Layer 0 guaranteed strongly connected via a protected spanning tree (deviation from SPEC §4) | [0012](adr/0012-layer0-reachability.md) (accepted) |
| 2026-12-09 | Vectors and queries with ‖v‖² > FLT_MAX/4 are rejected (distances stay finite); insert is all-or-nothing | — ([M2 decisions](progress/M2-hnsw/decisions.md)) |
| 2026-12-09 | Results record id-based recall (headline: README, resume) **and** tie-aware recall (ann-benchmarks style); added to the schema in M3 | [0010](adr/0010-benchmark-methodology.md) (accepted) |
| 2026-12-10 | Benchmarks: equal-recall QPS at 0.95 on each library's Pareto frontier, single-thread SIFT1M headline vs shipped hnswlib; same method on AWS c7i/c7g in M12 (headless runner, taskset, drift check, IMDS metadata) | [0010](adr/0010-benchmark-methodology.md) (accepted) |
| 2026-12-10 | ADR 0010 amended: portable hnswlib at the reference configuration only on ARM (same code as shipped); drift check on siftsmall. Saves about 4 h per local run | [0010](adr/0010-benchmark-methodology.md#amendments) |
| 2026-12-10 | CI: ARM + gcc ASan job runs with `detect_stack_use_after_return=0` (75 min → seconds); every ctest has `--timeout 600` | — (`.github/workflows/ci.yml` comment has the measurements) |
| 2026-12-10 | M3 harness: `sweep.py` builds what it measures; citability is decided per run, not per session; drift is symmetric (max/min − 1) | [0010](adr/0010-benchmark-methodology.md) |

## Open questions for the human
See [`progress/M2-hnsw/review.md`](progress/M2-hnsw/review.md#open-questions) (parent-fallback cost at scale; recall cost of pinned slots; both measured in M3).

## Later / ideas (not in scope yet)
- C++ HDF5 reader behind `VINDEX_HDF5` (GloVe in `vindex-bench`); today GloVe goes through Python only
- Brute-force MT scaling: 10 threads ≈ 1.43× one thread on SIFT1M. Measure whether that's bandwidth or P/E-core imbalance (thread sweep), then consider query-blocked scanning or work stealing

## Resume numbers
Placeholders on the resume until measured. Fill from results files only. (M1 measures baselines, not resume claims.)

| Resume claim (placeholder) | SPEC | Real value | Results file | Date |
|---|---|---|---|---|
| 0.95 recall@10 at 8K QPS | §12.1 | | | |
| within 15% of hnswlib | §12.1 | | | |
| 4× less memory | §12.3 | | | |
| (Tier 2) 200 SIGKILL crash tests, 0 lost writes | §6.8 | | | |
| (Tier 2) 1M-vector mmap cold start X ms | §12.6 | | | |
