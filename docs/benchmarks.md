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

## AWS: SIFT1M comparison (M12b)
Files: `bench/results/sweep-sift1m-sift1m-full-c7i.2xlarge-20261231-2dd1e65.json` and `…-c7g.2xlarge-…`, commit 2dd1e65, clean tree, single thread, k = 10, all builds pooled per library. **Both sessions are flagged by the drift check, so neither is citable (ADR 0010).** They are quoted under ADR 0010, Amendment 6, with the flag beside them.

QPS at recall@10 = 0.95 on **c7i** (x86, AVX-512):

| Library | QPS | vindex ÷ it |
|---|---|---|
| vindex | 7,178 | |
| hnswlib, shipped (`-march=native`) | 6,909 | 1.04× |
| hnswlib, portable | 5,369 | 1.34× |
| FAISS `IndexHNSWFlat` | 7,386 | |

On **c7g** (ARM, NEON):

| Library | QPS | vindex ÷ it |
|---|---|---|
| vindex | 5,669 | |
| hnswlib, shipped (`-mcpu=native`) | 2,950 | 1.92× |
| hnswlib, portable (M16 efC200 only) | 2,965 | not used in a ratio |
| FAISS `IndexHNSWFlat` | 8,149 | |

x86 against ARM, vindex only (both flagged):

| | c7i | c7g |
|---|---|---|
| vindex QPS at 0.95 | 7,178 | 5,669 |

- **FAISS is faster than vindex on both machines**, slightly on c7i and clearly on c7g (vindex reaches 0.70× of it).
- **On c7i, read vindex and hnswlib as on par.** The 4% lead is smaller than the difference between sessions: one build of vindex (M16 efC200) in the int8 session reached 7,772 QPS, above the nine pooled builds here. The cause was not investigated, and ratios are never built across files.
- **hnswlib has no ARM SIMD, but that does not explain most of the 1.92× on c7g.** In the ablation, vindex with scalar kernels kept 0.942–0.959 of its NEON speed there. The cause of the gap was not isolated.
- **Drift on c7i** (max change 0.132, limit 0.10): only FAISS moved (−11.7% start to end); vindex −0.03%, hnswlib +0.5% and +0.8%. FAISS's three samples agree within each process and differ between processes. The cause is unknown.
- **Drift on c7g** (0.102): everything slowed, FAISS −9.3%, hnswlib shipped −5.0%, portable −7.0%, vindex −1.2%. vindex's builds ran first, so a slowdown during the session would flatter the vindex ratios.

![c7i frontier](img/sweep-sift1m-sift1m-full-c7i.2xlarge-20261231-2dd1e65-frontier.png)
![c7g frontier](img/sweep-sift1m-sift1m-full-c7g.2xlarge-20261231-2dd1e65-frontier.png)

## AWS: int8 quantization (M7, ADR 0004)
Files: `bench/results/extras-sift1m-c7i.2xlarge-20261231-2dd1e65.json` and `…-c7g.2xlarge-…`. SIFT1M, M = 16, efC = 200, single thread; drift 0.021 (c7i) and 0.023 (c7g). QPS at recall@10 = 0.95, interpolated as in Method; in brackets, the ratio to f32.

| Search | c7i | c7g |
|---|---|---|
| f32 | 7,772 | 6,001 |
| int8, no re-rank | 10,540 (1.36×) | 10,756 (1.79×) |
| int8, re-rank 20 | 11,651 (1.50×) | 12,093 (2.02×) |
| int8, re-rank 50 | 11,346 (1.46×) | 11,692 (1.95×) |

Vector storage: 512 MB → 128 MB (4×); with graph links, 2.40× smaller. Resident memory on c7i: 745 MB with f32, 361 MB after `quantize()`, 873 MB after re-ranked searches had paged the f32 file back into the page cache.

## AWS: build scaling (M6)
Same files. One SIFT1M build per thread count, unpinned; **indicative** (ADR 0010, Amendment 5). In brackets, the speedup over one thread.

| Threads | c7i | c7g |
|---|---|---|
| 1 | 356 s (1.0×) | 485 s (1.0×) |
| 2 | 174 s (2.0×) | 249 s (1.9×) |
| 4 | 88 s (4.1×) | 128 s (3.8×) |
| 8 | 68 s (5.2×) | 66 s (7.3×) |

## AWS: ablation (ADR 0001 Amendment 2, ADR 0002)
Files: `bench/results/sweep-sift1m-sift1m-ablation-c7i.2xlarge-20261230-814b154.json` and `…-c7g.2xlarge-…`, commit 814b154, three rounds each, no drift flagged. The default in these files is **no prefetch**; it changed afterwards. Each cell is the variant's QPS over the same round's default at equal `ef` (equal recall): + faster, − slower, = no measurable difference.

**c7i.2xlarge (Intel Xeon Platinum 8488C, AVX-512)**

| Variant | ef 32 | ef 48 | ef 64 | ef 96 | ef 128 | Build (ratio) | Links MiB |
|---|---|---|---|---|---|---|---|
| default | 10,661 | 7,646 | 6,015 | 4,220 | 3,278 | 392.5 s | 139.3 |
| nested | 0.896 − [0.82–0.92] | 0.881 − [0.86–0.93] | 0.899 − [0.84–0.90] | 0.852 − [0.84–0.89] | 0.848 − [0.85–0.88] | 457.9 s (1.17×) | 139.2 |
| unordered | 0.652 − [0.62–0.71] | 0.660 − [0.63–0.68] | 0.639 − [0.63–0.66] | 0.625 − [0.61–0.64] | 0.633 − [0.63–0.63] | 652.4 s (1.66×) | 139.3 |
| bitset | 0.980 = [0.94–1.08] | 0.993 = [0.95–1.13] | 0.998 = [0.99–1.04] | 1.009 = [1.00–1.02] | 1.041 + [1.00–1.05] | 388.6 s (0.99×) | 139.3 |
| prefetch-next | 1.034 = [1.02–1.12] | 1.045 + [1.01–1.10] | 0.999 = [1.00–1.02] | 1.036 = [0.98–1.04] | 1.010 = [1.01–1.05] | 392.3 s (1.00×) | 139.3 |
| prefetch-all | 1.017 = [1.00–1.08] | 1.001 = [0.96–1.08] | 1.056 = [0.99–1.06] | 1.039 = [1.02–1.06] | 1.022 = [1.00–1.04] | 388.2 s (0.99×) | 139.3 |
| scalar | 0.587 − [0.57–0.67] | 0.601 − [0.60–0.62] | 0.611 − [0.61–0.62] | 0.621 − [0.61–0.63] | 0.626 − [0.62–0.64] | 604.8 s (1.54×) | 139.3 |
| avx2 | 0.899 − [0.90–0.99] | 0.906 − [0.89–0.97] | 0.907 − [0.90–0.91] | 0.915 − [0.90–0.94] | 0.912 − [0.84–0.93] | 425.1 s (1.08×) | 139.3 |

**c7g.2xlarge (AWS Graviton3, NEON)**

| Variant | ef 32 | ef 48 | ef 64 | ef 96 | ef 128 | Build (ratio) | Links MiB |
|---|---|---|---|---|---|---|---|
| default | 6,294 | 4,546 | 3,610 | 2,536 | 1,991 | 648.8 s | 139.3 |
| nested | 0.889 − [0.88–0.92] | 0.897 − [0.86–0.91] | 0.903 − [0.88–0.93] | 0.907 − [0.90–0.92] | 0.902 − [0.90–0.91] | 714.7 s (1.11×) | 139.2 |
| unordered | 0.814 − [0.76–0.82] | 0.750 − [0.75–0.78] | 0.729 − [0.71–0.78] | 0.742 − [0.71–0.74] | 0.738 − [0.70–0.74] | 933.4 s (1.45×) | 139.3 |
| bitset | 1.001 = [0.95–1.04] | 0.994 = [0.98–0.99] | 0.992 = [0.97–1.09] | 0.984 = [0.98–1.03] | 1.010 = [1.00–1.02] | 634.6 s (0.98×) | 139.3 |
| prefetch-next | 1.297 + [1.21–1.35] | 1.322 + [1.30–1.33] | 1.305 + [1.30–1.41] | 1.333 + [1.31–1.37] | 1.352 + [1.27–1.35] | 514.0 s (0.79×) | 139.3 |
| prefetch-all | 1.298 + [1.28–1.37] | 1.334 + [1.32–1.35] | 1.321 + [1.31–1.40] | 1.360 + [1.36–1.37] | 1.347 + [1.31–1.37] | 503.6 s (0.78×) | 139.3 |
| scalar | 0.942 − [0.92–0.96] | 0.950 − [0.93–0.97] | 0.943 − [0.91–0.98] | 0.944 − [0.94–0.97] | 0.959 − [0.94–0.97] | 661.6 s (1.02×) | 139.3 |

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
