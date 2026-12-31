# Progress: Vector-Index

**Active tasks:** M12b, the write-up of the AWS runs (`docs/aws-results`, on top of `task/M12b-ssm-role`). Next: push, PR, CI.

Details per milestone: [`docs/progress/`](progress/README.md).

## Done
- Codex project setup (2026-12-16) added explicit skills for the shared workflows, reviewer and test-writer roles, formatting and fast-test hooks, and command rules. See [activation instructions](../AGENTS.md#codex-setup).
- Starter kit (agent setup, SPEC, CI, C++20/CMake scaffold)
- **M1** (2026-12-08): loaders, scalar distances, brute force, recall@k, `vindex-bench` JSON, `fetch_data.sh`, hnswlib harness. See [`progress/M1-loaders-bruteforce/`](progress/M1-loaders-bruteforce/summary.md).
- **M2** (2026-12-09, PRs #3 and #4 merged): single-thread HNSW with flat layer 0, generation visited set and a guaranteed strongly connected layer 0. siftsmall recall@10 0.969 at ef = 16. The ablation variants (nested store, bitset and hash-set visited) are proven identical. See [`progress/M2-hnsw/`](progress/M2-hnsw/summary.md).
- **M3a** (2026-12-10): the comparison harness. `sweep.py` runs vindex, hnswlib (shipped and portable) and FAISS over a grid in one resumable, headless session (the command M12 will run on AWS); `analyze.py` gives QPS at recall 0.95 and decides citability from every run's provenance. Smoke-tested end to end on siftsmall, in CI on every PR. Merged (PR #5).
- **M3b** (2026-12-10): SIFT1M, all four libraries, one citable session (`bench/results/sweep-sift1m-sift1m-full-20261210-bb0dddc.json`). QPS at recall@10 0.95, single thread, Apple M5, scalar kernels: **vindex 6,191**, hnswlib shipped 3,493 (**1.77×**), FAISS 7,210. 0 parent fallbacks at 1M; pinned tree links cost no measurable recall. Mac-only and flattered by hnswlib's scalar ARM loop: not a resume claim. Merged (PR #6). See [`progress/M3-comparison-harness/`](progress/M3-comparison-harness/summary.md).
- **M4** (2026-12-12, PRs #7 and #8 merged): ablation variants (nested links, `unordered_set`/bitset visited, two prefetch strategies) proven to return identical results; `search_with_stats()`; Low Power Mode capture; FAISS counters; round-robin ablation rounds. Three SIFT1M sessions on the Mac failed the drift check (committed as indicative evidence): prefetch-all looks like 1.16–1.20× search and 0.88× build; vindex does within 4% of FAISS's distance computations per query. Defaults unchanged; citable ablation moves to M12. See [`progress/M4-ablations/`](progress/M4-ablations/summary.md).
- **M5** (2026-12-23, PR #10 merged): AVX2, AVX-512 and NEON kernels with runtime dispatch, all run in CI (AVX-512 under Intel SDE); micro-benchmarks; callgrind gate (+5% limit). NEON is 1.22× scalar on L2² at 128 dims and 1.88× at 1536 on the Mac (`bench/results/kernels-20261223-f7743fb.json`); siftsmall ids unchanged. See [`progress/M5-simd/`](progress/M5-simd/summary.md).
- **M6** (2026-12-23, PR #11 merged): parallel `add_batch`, concurrent `add` and searches during inserts, clean under TSan; one thread still builds the same graph. SIFT1M builds 3.79× faster with 8 threads on the Mac, indicative (`bench/results/vindex-hnsw-sift1m-M16-efc200*-20261223-d0b1b3e.json`). See [`progress/M6-concurrency/`](progress/M6-concurrency/summary.md).
- **M12a** (2026-12-23, PR #13 merged): cloud benchmark infrastructure. CDK stacks, the instance script and `bench/cloud.py`, tested against fake AWS commands; CI runs the real script on x86 and ARM. The first deploy and final runs were M12b (below). See [`progress/M12-cloud-infra/`](progress/M12-cloud-infra/summary.md) and the [runbook](runbooks/cloud-bench.md).
- **M10** (2026-12-24, PR #17 merged): Python bindings (NumPy in and out, no copy of the input, GIL released), wheels for Linux x86_64 and aarch64 and macOS arm64, a harness adapter, and a demo that finds passages in this repo's docs. The package is `vindex-hnsw`, imported as `vindex`. Nothing is published yet: that takes a `v*` tag. See [`progress/M10-python-bindings/`](progress/M10-python-bindings/summary.md).
- **M7** (2026-12-24, PR #15 merged): int8 kernels (scalar, NEON, AVX2), a global-scale quantizer, `Index::quantize(path)` and exact re-ranking from a mapped f32 file. SIFT1M: 4× smaller vector storage, 2.40× smaller vectors + links; at recall@10 0.95 on the Mac, 27,942 QPS against 13,822 for f32, indicative. Resident memory did not fall with a warm page cache (`bench/results/vindex-hnsw-sift1m-M16-efc200-int8-20261224-d3c3772.json`). See [`progress/M7-quantization/`](progress/M7-quantization/summary.md).
- **M8** (2026-12-25, PRs #21 and #22 merged): `save`, `load` and read-only `open_mmap` with file format version 1 (ADR 0007), crash-safe replacement, a loader that checks checksums and graph structure, loader fuzzing in CI, Python `save`/`load`. SIFT1M cold start to the first result: 0.578 s mapped against 1.160 s loaded; Mac, indicative (`bench/results/startup-sift1m-20261225-1ebbf82.json`). See [`progress/M8-persistence/`](progress/M8-persistence/summary.md).
- **M9a** (2026-12-26, PR #23 merged): `remove()`, `compacted()` and tombstones in file version 2. On siftsmall removals cost work, not recall: 1.20 times the distances of a compacted index with 20% removed, at ef 64. See [`progress/M9-deletes-filters/`](progress/M9-deletes-filters/summary.md).
- **M9b** (2026-12-26, PR #24 merged): tags, `search_filtered()` with a planner that walks the graph or scans the matches, and tags in file version 2, which is now frozen. See [`progress/M9-deletes-filters/`](progress/M9-deletes-filters/summary.md).
- **M11a** (2026-12-26, PR #25 merged): a durable `Collection` with a group-commit log, snapshots, recovery and compaction (ADR 0015). 200 `SIGKILL` runs lost no acknowledged write; that covers a killed process, not a power cut. Saved indexes also open faster, through cheaper link checks and CRC-32C with the CPU's instructions, which replaced the planned mapped links. SIFT1M cold start to the first result: 0.408 s mapped, before 0.578 s; Mac, indicative (`bench/results/startup-sift1m-20261226-23db630.json`). See [`progress/M11-server/`](progress/M11-server/summary.md).

- **M11b** (PR #26, checked on AWS 2026-12-30): HTTP server, S3 copies, image; server benchmark on c7i and c7g; a deployed server passed kill, restore and reboot checks. See [`progress/M11-server/results.md`](progress/M11-server/results.md).
- **M12b** (2026-12-30 and 31): SIFT1M ablation, int8, build scaling and the full comparison on c7i and c7g. Prefetching every neighbour is now the default (ADR 0001, Amendment 2); AVX-512 stays first (ADR 0002). Both full comparisons are flagged for drift and quoted as not citable (ADR 0010, Amendment 6). See [`benchmarks.md`](benchmarks.md).

## Next
1. Push `docs/aws-results`, open the PR, and decide on the callgrind gate (below).
2. Fill the resume from the table below.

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
| 2026-12-10 | Per-search counters come from a separate `search_with_stats()` call, not a `VINDEX_STATS` build option: plain `search()` has no counting code, and nothing is stored on the index, so it stays correct under concurrent search (M6). SPEC §9 updated | — ([`tasks/M4.md`](tasks/M4.md)) |
| 2026-12-10 | macOS Low Power Mode is recorded and makes a session not citable (it was on during the M4 probes and probably during M3b) | [0010](adr/0010-benchmark-methodology.md) (applied in M4a) |
| 2026-12-11 | M4 measures two prefetch strategies (next neighbour, SPEC §6.1; all neighbours before any distance), chosen after the 200K probe; the ablation session adds one FAISS unit so both libraries' counters come from one session. Equal-`ef` comparison is allowed only between variants proven to return identical ids | [0010](adr/0010-benchmark-methodology.md#amendments) (Amendment 3) |
| 2026-12-12 | Ablation grids may run in round-robin rounds, each variant paired with the same round's default. Three Mac SIFT1M sessions failed the drift check, so the citable ablation and the default decision move to the AWS run (M12); defaults stay unchanged | [0010](adr/0010-benchmark-methodology.md#amendments) (Amendment 3) |
| 2026-12-23 | M5 is f32 only; int8 kernels move to M7, where they are first used. AVX-512 is tested in CI under Intel SDE. The callgrind gate builds the PR and its merge base in one job, with no stored baseline | — ([`tasks/M5.md`](tasks/M5.md)) |
| 2026-12-23 | Hand-written intrinsics, one file per target, dispatched at run time through function pointers; kernels take raw pointers inside `src/distance/` only | [0002](adr/0002-simd-strategy.md) (accepted) |
| 2026-12-23 | Dispatch stays per distance call: it costs over 5% of a 128-dim call but about 0.3 µs per query. ADR 0002's limit is now 1% of a query. SIMD does not explain FAISS's M3b lead on the Mac: it saves about 1 µs of a 23 µs gap (estimate) | [0002](adr/0002-simd-strategy.md), [M5 results](progress/M5-simd/results.md) |
| 2026-12-23 | Searches read neighbour lists with atomic loads and never lock; writers lock one node at a time; a new node is linked to its fixed parent first, so layer 0 stays strongly connected | [0003](adr/0003-concurrency-model.md) (accepted) |
| 2026-12-23 | Cloud runs: a kept stack (bucket, budget) and an ephemeral one; machines terminate themselves (after upload, or at a 14 h cap); Ubuntu 24.04 with clang. About $10 per full session instead of SPEC's $3. The runner leaves the stack up if a result couldn't be uploaded or contact is lost | [0014](adr/0014-cloud-benchmark-infrastructure.md) (accepted, Amendment 1) |
| 2026-12-23 | Python: the bindings add rows one by one from several threads (no copy, not all-or-nothing); strict float32 input; one stable-ABI wheel per platform for Python 3.12+; distributed as `vindex-hnsw` because PyPI's `vindex` is unrelated | [0013](adr/0013-python-bindings.md) (accepted) |
| 2026-12-23 | int8 uses one global scale and compares codes with codes; an index is built in f32, converted once with `quantize(path)` and then read-only; the caller picks the re-rank depth (suggested 5k) | [0004](adr/0004-quantization-and-rerank.md) (accepted) |
| 2026-12-23 | `quantize()` refuses a path that exists; on a quantized index the 3-argument `search()` does not re-rank | — ([M7 decisions](progress/M7-quantization/decisions.md)) |
| 2026-12-24 | M8: `load()` checks everything; `open_mmap()` skips only the f32 rows' checksum, maps only those rows and is read-only. Format version 1 has no tombstones or metadata; M9 adds them as version 2, and readers reject newer versions | [0007](adr/0007-on-disk-format.md) (accepted) |
| 2026-12-25 | M11 also maps the links, because a cold SIFT1M start with only the f32 rows mapped takes 0.578 s to the first result (Mac, indicative, `bench/results/startup-sift1m-20261225-1ebbf82.json`). The file format allows it. To settle in M11's plan: today every link is read and checked at open, and an unchecked link can cause an out-of-bounds read, so ADR 0007 needs an amendment first | [0007](adr/0007-on-disk-format.md) |
| 2026-12-25 | M9: tombstones, and compaction by rebuilding into a new index that the caller swaps in. `size()` counts live vectors. File version 2 is frozen when M9b merges | [0005](adr/0005-delete-strategy.md) (accepted), [0007](adr/0007-on-disk-format.md) (Amendment 1) |
| 2026-12-25 | M9 is two parts. The SIFT1M filter benchmark (§12.5) is deferred, so the planner compares distance counts, not times | — ([`tasks/M9.md`](tasks/M9.md)) |
| 2026-12-26 | M11 is two parts: M11a (durable collection, mapped links) and M11b (HTTP server, S3, image, benchmark). Writes get 503 during a compaction. Server collections are f32 only. ADRs 0015 and 0016 are reserved for M11 | — ([`tasks/M11.md`](tasks/M11.md)) |
| 2026-12-26 | Our own log of upsert and delete requests, plus full snapshots with `Index::save`. One thread per collection does all the writing; group commit has no timer by default | [0015](adr/0015-wal-snapshots-and-recovery.md) (accepted) |
| 2026-12-26 | Faster checks replace the mapped links planned for M11a: a profile showed that checking the links, not reading them, takes most of a cached open, and the server opens with `load()`, which mapping would not help | [0007](adr/0007-on-disk-format.md) (Amendment 2, accepted) |
| 2026-12-30 | SSM commands are sent as a role in the stack: AWS refuses them from an `aws login` session | [0014](adr/0014-cloud-benchmark-infrastructure.md) (Amendment 3) |
| 2026-12-31 | Prefetching every neighbour's vector is the default | [0001](adr/0001-graph-memory-layout.md) (Amendment 2) |
| 2026-12-31 | AVX-512 stays ahead of AVX2: AVX2 ran at 0.899–0.915 of its speed on c7i | [0002](adr/0002-simd-strategy.md) |
| 2026-12-31 | The two flagged full comparisons are quoted as not citable, without a rerun | [0010](adr/0010-benchmark-methodology.md#amendments) (Amendment 6) |

## Open questions for the human
- **M12b, callgrind gate:** prefetching by default costs 5.24% more instructions on insert (limit 5%, measured on ARM in a container), though builds are faster on c7g. CI measures x86 and has not run. Accept, or make inserts skip the prefetch?
- **M12b, drift checks:** three result files have been flagged (the siftsmall trial on c7i and both full comparisons). ADR 0014 says to revisit if this happens often; the FAISS reference point differs between processes on c7i for unknown reasons.
- **M7:** re-ranking 20 matched f32 on SIFT1M. ADR 0004's suggestion stays 50 as margin; lower it after more datasets? (Assumed: keep 50.)
- **M10:** confirm the MIT licence, the name in it, and the package name `vindex-hnsw` before the first release tag.
- None blocking. M2's two questions are answered in [`progress/M2-hnsw/review.md`](progress/M2-hnsw/review.md#open-questions). Observations for M4/M12 are in [`progress/M3-comparison-harness/review.md`](progress/M3-comparison-harness/review.md#open-questions).
- Local benchmarks: the Mac failed the drift check three times (up to 2× speed swings, AC, Low Power Mode off, idle overnight). Are Mac numbers acceptable as indicative only until M12, or should M12 move earlier for anything citable? (Assumed: indicative until M12.)
- CI lint takes 11–21 min (clang-tidy over 8 graph instantiations). Worth caching clang-tidy results in CI?

## Later / ideas (not in scope yet)
- The §12.5 filter benchmark: SIFT1M, four selectivities, crossover plot (dropped from M9)
- int8 in the Python bindings: M10 and M7 are both merged, and the bindings don't expose it yet (`quantize()` and `rerank_k`; SPEC §6.9 calls it `quant`)
- README: building from source on a Mac needs a newer compiler than AppleClang 17, which hides `std::jthread` (21 works); say so in Setup
- FAISS's M3b lead: look at memory access next (prefetch, layout), not arithmetic
- Universal macOS wheels (M10) need AVX flags per architecture slice
- C++ HDF5 reader behind `VINDEX_HDF5` (GloVe in `vindex-bench`); today GloVe goes through Python only
- Brute-force MT scaling: 10 threads ≈ 1.43× one thread on SIFT1M. Measure whether that's bandwidth or P/E-core imbalance (thread sweep), then consider query-blocked scanning or work stealing

## Resume numbers
Placeholders on the resume until measured. Fill from results files only. (M1 measures baselines, not resume claims.)

| Resume claim (placeholder) | SPEC | Real value | Results file | Date |
|---|---|---|---|---|
| 0.95 recall@10 at 8K QPS | §12.1 | **7,178 QPS** at 0.95, c7i, single thread; **not citable: drift check flagged** | `bench/results/sweep-sift1m-sift1m-full-c7i.2xlarge-20261231-2dd1e65.json` | 2026-12-31 |
| within 15% of hnswlib | §12.1 | **1.04× hnswlib (shipped)** on c7i, so on par; **not citable: drift check flagged**. FAISS: 7,386 QPS | same file | 2026-12-31 |
| 4× less memory | §12.3 | **4× smaller vector storage** (vectors + links: 2.40×). Say it that way, not "4× less memory" | `bench/results/extras-sift1m-c7i.2xlarge-20261231-2dd1e65.json` | 2026-12-31 |
| int8 raises QPS | §12.3 | **1.50×** at recall 0.95 on c7i (re-rank 20) | same file | 2026-12-31 |
| (Tier 2) durable writes, search latency | §6.8 | **4,978 writes/s**; separately **15,276 searches/s, p99 5.56 ms** (64 clients, recall 0.963), c7i, before prefetch became default | `bench/results/server-sift1m-c7i.2xlarge-20261230-814b154.json` | 2026-12-30 |
| (Tier 2) 200 SIGKILL crash tests, 0 lost writes | §6.8 | **200 kills, 0 lost**, on the Mac; on AWS 5 kills, 0 lost | `docs/progress/M11-server/results.md` | 2026-12-30 |
| (Tier 2) 1M-vector mmap cold start X ms | §12.6 | 408 ms, Mac, indicative | `bench/results/startup-sift1m-20261226-23db630.json` | 2026-12-26 |
