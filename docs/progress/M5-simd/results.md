# M5: results

## Kernel micro-benchmarks (Apple M5, macOS, local)
Source: `bench/results/kernels-20261223-f7743fb.json`, written by `make bench-kernels` at commit f7743fb (clean tree, AC power, Low Power Mode off). Medians of 9 repetitions in ns per call, single thread, vectors in cache. The widest spread is 9.8%, so no result is flagged unstable.

"Scalar" is our portable C++, which clang already vectorises with NEON. "Dispatched" is the public function.

| Dims | L2² scalar | L2² NEON | L2² dispatched | Scalar / NEON | dot scalar | dot NEON | dot dispatched | Scalar / NEON |
|---|---|---|---|---|---|---|---|---|
| 96 | 4.87 | 3.94 | 4.28 | 1.23× | 4.19 | 3.88 | 4.18 | 1.08× |
| 100 | 6.41 | 4.09 | 4.38 | 1.57× | 5.21 | 4.09 | 4.35 | 1.27× |
| 128 | 6.40 | 5.25 | 5.55 | 1.22× | 5.25 | 5.17 | 5.46 | 1.02× |
| 384 | 25.50 | 16.13 | 16.28 | 1.58× | 19.82 | 15.15 | 15.56 | 1.31× |
| 768 | 56.02 | 34.34 | 34.49 | 1.63× | 49.83 | 30.93 | 31.24 | 1.61× |
| 1536 | 136.30 | 72.51 | 74.86 | 1.88× | 112.57 | 67.42 | 67.50 | 1.67× |

- **NEON is worth keeping for L2² at every size, and for both functions from 384 dims up.** At 128 dims, dot gains almost nothing.
- **Dispatch** adds 0.30 ns to L2² and 0.29 ns to dot at 128 dims (5.8% and 5.6% of a call). That is above ADR 0002's original 5% per-call limit, so the limit was amended to 1% of a query (approved by the human). At about 1,000 calls per query (M4: 1,004.5 at ef 48) it is about 0.3 µs.
- Two earlier runs the same day, with other jobs on the machine, had spreads of up to 102% and were not used. They predate the results schema and are not committed.

## Does SIMD explain FAISS's lead in M3b? Not on the Mac
- M3b (`bench/results/sweep-sift1m-sift1m-full-20261210-bb0dddc.json`) has vindex at 6,191 QPS and FAISS at 7,210 at recall 0.95: about 162 µs against 139 µs per query, a gap of about 23 µs.
- At about 1,000 distances per query, going from scalar to dispatched NEON at 128 dims saves about 1 µs. Even removing the whole in-cache scalar kernel time would save only about 6 µs.
- So the lead has another cause. Most of a query is not arithmetic; waiting for memory is the first suspect, which fits M4's indicative gain from prefetching.
- This is an estimate that combines three files, not a measurement of a full search. No SIFT1M session was run for M5.

## Correctness on siftsmall (M 16, efC 200, seed 100)
- recall@10 at ef 16 is 0.969 with NEON, AVX2 (under Rosetta) and scalar, and is now asserted exactly.
- The ablation smoke sweep returned identical ids for `kernel=scalar` and NEON at ef 16 and 64 in both rounds. Its timings are not usable (drift 0.269, other jobs running).

## Callgrind gate (Linux arm64 container, NEON)
| Case | Insert | Search | Result |
|---|---|---|---|
| Same commit built twice | 5,721,426,325 → 5,721,426,325 | 25,071,294 → 25,071,294 | pass (0.00%) |
| Main loop of the NEON kernels disabled | 5,721,426,330 → 7,030,999,738 | 25,071,294 → 30,980,934 | **fail** (+22.89%, +23.57%) |
| Base without the driver | 5,721,426,330 | 25,071,294 | "NOT COMPARED", exit 0 |

These are console figures from local runs, not results files.
