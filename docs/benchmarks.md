# Benchmarks: Vector-Index

Methodology and results. Every number here is copied from a file in `bench/results/`. The schema is in `bench/SCHEMA.md`.

## Method (ADR 0010)
**Running a comparison.** One command per session, the same locally and on AWS (M12):
```
cd bench && uv run python sweep.py --grid grids/sift1m-full.json --dataset sift1m
uv run python analyze.py results/sweep-sift1m-sift1m-full-<date>-<sha>.json --plots ../docs/img
```
- `sweep.py` first builds what it measures: `vindex-bench` from this tree (release preset) and both hnswlib environments. Then a drift check on siftsmall, one subprocess per (library, M, efC) from the grid file, the drift check again, and a merge into one session file in `bench/results/`. Exit codes: 0 ok, 1 a unit failed (rerun to resume), 2 bad grid or arguments, 3 drift flagged, 4 merge or validation failed (not resumable).
- **Resuming:** progress lives in `bench/work/<session-id>/`. Rerunning the same command skips finished units. A different commit is refused, and so is rerunning a finished session; `--fresh` starts over. Each invocation's host block (power, pinning) is kept, and stage times add up across invocations.
- **Libraries:** `vindex-bench --algorithm hnsw`; hnswlib in two environments the harness builds itself (`bench/hnswlib_envs.py`: shipped `-march=native`, portable `HNSWLIB_NO_NATIVE=1`); FAISS `IndexHNSWFlat` with one OpenMP thread. On arm64, portable hnswlib runs only M=16, efC=200 (ADR 0010 Amendment 1).
- **Timing:** QPS from batch passes, latency from a separate per-query pass, load and build excluded. Warmup, then `runs` samples of at least `min_sample_seconds`; median reported, every sample kept. A spread over 10% is rerun at most twice, then the point is kept and marked `unstable`.
- **Recall:** id-based recall@k is the headline. The merge recomputes it from each library's returned ids and adds tie-aware recall (ann-benchmarks' definition: within the true k-th distance + 1e-3, distances recomputed in float64).
- **Reading it:** each library's frontier pools all its builds; QPS at recall 0.95 is interpolated in (recall, log10 QPS) and never extrapolated. The headline ratio is vindex / hnswlib-shipped.
- **Machine:** Linux pins every run with `taskset` and records the CPU's SMT siblings; macOS sets QoS user-interactive (a hint, not a pin). Host details (instance type and AMI via IMDSv2 on EC2, governor, turbo, SMT, power) go into the session file.
- **Drift** is `max(start, end) / min(start, end) − 1` per library, so a slowdown and a speedup of the same size count the same.
- **Citable** only when `analyze.py` finds no reason against it. It checks every run, not just the session header: one commit and a clean tree for every run, a `vindex-bench` built by `sweep.py` with no sanitizers, a known CPU model, no invocation on battery or with macOS Low Power Mode on (recorded from M4), unchanged pinning, a complete session, drift not flagged, and no unstable point in an interpolation.
- **Ablations (M4):** `sweep.py --grid grids/sift1m-ablation.json` runs each vindex variant (link store, visited set, prefetch) as its own unit and fails the merge unless every variant returned the default's ids at every `ef`. `analyze.py --ablation` then compares them at equal `ef` (equal recall, ADR 0010 Amendment 3): QPS ratio to the default with a verdict that counts a difference only beyond both points' spreads, build time, link-store bytes, and mean work per query (distances, visited nodes, hops) next to FAISS's own counters. Counts come from a separate untimed pass, so they never slow the timed ones. A difference counts only beyond both points' spreads and a noise floor: the larger of 0.04 and the default's own change between its run before the variants and a second run after them (the `default-end` unit). Counter definitions match FAISS 1.16.1's `hnsw_stats`, except that vindex also counts the entry-point distance (+1 per query).

## int8 quantization (M7, ADR 0004)
```
build/release/vindex-bench --dataset sift1m --algorithm hnsw --quant int8 --rerank-k 0,20,50,100
```
One build: the f32 sweep, then `quantize()`, then every `ef` again per re-rank depth on the same graph, with a memory sample at each stage (`bench/SCHEMA.md`). The f32 vectors go to a scratch file next to the results file, which is unlinked at once; use a directory on a real disk (not a `tmpfs`). The page cache is warm, so re-rank reads cost no disk I/O here. Compare QPS only at equal recall: equal `ef` means a different search list once `rerank_k > ef`. SIFT1M on the Mac (indicative, one run; `bench/results/vindex-hnsw-sift1m-M16-efc200-int8-20261224-d3c3772.json`): 4× smaller vector storage, 2.40× smaller vectors + links; at recall@10 0.95, 27,942 QPS with int8 against 13,822 with f32. Resident memory did not fall with a warm page cache. Tables and caveats: `docs/progress/M7-quantization/results.md`.

## M3: SIFT1M comparison (Apple M5, macOS, scalar kernels, local)
File: `bench/results/sweep-sift1m-sift1m-full-20261210-bb0dddc.json`. One session, commit bb0dddc, clean tree, AC power, drift 0.043; citable per `analyze.py`. Single thread, k = 10, all 9 (M, efC) builds pooled per library.

| Library | QPS at recall@10 = 0.95 | Fastest measured ≥ 0.95 |
|---|---|---|
| **vindex** | **6,191** | 6,154 at 0.9505 (M32 efC400 ef32) |
| hnswlib (shipped, `-march=native`) | 3,493 | 3,461 at 0.9507 (M32 efC400 ef32) |
| hnswlib (portable; M16 efC200 only) | 3,526 | 3,052 at 0.9633 |
| FAISS `IndexHNSWFlat` | 7,210 | 6,896 at 0.9522 (M16 efC400 ef48) |

**vindex / hnswlib shipped = 1.77×.** FAISS is shown for reference.

![Recall vs QPS, each library's frontier](img/sweep-sift1m-sift1m-full-20261210-bb0dddc-frontier.png)
![Same build for every library, M16 efC200](img/sweep-sift1m-sift1m-full-20261210-bb0dddc-m16-efc200.png)

**Low Power Mode:** not recorded in this session (the field was added in M4). It was on during the M4 probes and was probably on here too, so absolute QPS may be low. It likely affected every library similarly (one session, stable conditions: drift 0.043), but that was not measured: a frequency cap can slow compute-bound and memory-bound code by different amounts.

**Read with care:** hnswlib has no ARM SIMD, so on this Mac its distance loop is a serial add chain while ours keeps 8 partial sums. The ratio will look very different on x86 (M12), where hnswlib uses AVX-512 and we stay scalar until M5. Not a resume claim.

Equal-parameter recall, build times, parent fallbacks, unstable points: `docs/progress/M3-comparison-harness/results.md`.

## M1 baselines (Apple M5, local)
| What | Key numbers | File |
|---|---|---|
| Brute force SIFT1M, 1 thread | 58.95 QPS, recall@10 0.99944 (ties in GT, 0 errors) | `bench/results/bruteforce-sift1m-t1-20261209-1461ad9.json` |
| Brute force SIFT1M, 10 threads | 84.62 QPS (1.43× of 1 thread; cause not yet measured) | `bench/results/bruteforce-sift1m-t10-20261209-e8ea361.json` |
| hnswlib siftsmall M=16 efC=200 | ef=16: recall 0.968 @ 41222 QPS; ef=128: recall 1.000 @ 8670 QPS | `bench/results/hnswlib-siftsmall-20261209-e8ea361.json` |

Full tables and caveats: `docs/progress/M1-loaders-bruteforce/results.md`.
