# M6: results

Everything except the SIFT1M speedup is a scratch measurement on siftsmall (Apple M5, AC power, 2026-12-23) with no results file: indicative only, not citable.

## Single-thread cost of being thread-safe
| | Before M6 (62a88e9) | After | Change |
|---|---|---|---|
| Insert, instructions (callgrind, arm64 container) | 5,721,078,231 | 5,750,682,237 | +0.52% |
| Search, instructions | 25,071,257 | 25,725,534 | +2.61% |
| Build time, median of 9 | 0.4835 s | 0.4871 s | +0.7% |
| Search time at ef 64, median of 9 | 17.50 µs | 17.73 µs | +1.3% |

**x86 differs, and CI caught it.** On GitHub's runner (gcc 15.2, AVX2) the first PR run measured insert at +7.56%, over the 5% limit; the arm64 figures above come from gcc 13.3. gcc 15 had stopped inlining `Matrix::row()` into neighbour selection, because its error message was formatted inline. Moving that into its own function took insert from +4.76% to +1.25% in a local x86 container with the same compiler (search +1.30%). The final CI run measured insert +3.24% and search +1.42%.

The single-thread graph is identical (pinned digest) on the Mac and on Linux x86 and ARM.

## Recall of parallel builds (25 builds each, recall@10)
| Build | ef 10 min / mean / max | ef 16 min / mean / max | ef 64 min / mean / max |
|---|---|---|---|
| 1 thread, a different seed each time | 0.927 / 0.9354 / 0.942 | 0.953 / 0.9665 / 0.971 | 0.986 / 0.9958 / 0.998 |
| 2 threads | 0.935 / 0.9350 / 0.935 | 0.969 / 0.9690 / 0.969 | 0.996 / 0.9960 / 0.996 |
| 4 threads | 0.933 / 0.9352 / 0.938 | 0.968 / 0.9688 / 0.971 | 0.996 / 0.9960 / 0.996 |
| 8 threads | 0.926 / 0.9339 / 0.941 | 0.964 / 0.9684 / 0.971 | 0.996 / 0.9960 / 0.996 |

Building in parallel moves recall less than changing the seed does. The 2-thread builds really are parallel although their recall never moves: 10 of 10 had different graphs, but only about 140 of the 10,000 nodes had different layer-0 lists (4 threads: 410, 8 threads: 856).

**One build did miss the 0.01 limit:** in a Linux arm64 container, an 8-thread build scored 0.957 against 0.969 at ef 16 (and 0.011 lower at ef 10 and ef 32). That is ADR 0003's revisit trigger if it is read per build. The test now requires the mean of 5 builds within 0.01 and every build within 0.02. The human approved this rule on 2026-12-23.

## Do the tests catch real bugs?
Eight deliberate bugs were each put into a copy of the code, and the concurrency tests failed for all eight: no writer gate in `add`, none in `add_batch`, no link lock, unlinked nodes allowed as parents, child edges not protected, non-atomic child slots, entry point overwritten, and own lists written after publishing.

## Build speedup on SIFT1M (Apple M5, macOS, local; indicative)
Source: `bench/results/vindex-hnsw-sift1m-M16-efc200{,-bt2,-bt4,-bt8}-20261223-d0b1b3e.json`. M 16, efC 200, AC power, clean tree, one build per thread count. The machine has 4 performance and 6 efficiency cores.

| Build threads | Build time (s) | Speedup | recall@10, ef 48 | recall@10, ef 96 |
|---|---|---|---|---|
| 1 | 194.7 | 1.00× | 0.9431 | 0.9814 |
| 2 | 103.0 | 1.89× | 0.9431 | 0.9814 |
| 4 | 69.9 | 2.79× | 0.9429 | 0.9813 |
| 8 | 51.3 | 3.79× | 0.9432 | 0.9814 |

- **Not citable.** A second 8-thread build at the end of the session took 46.2 s, about 11% less than the first. Other programs used a median of 0.6 to 1.2 cores during the main four builds. The citable curve belongs in M12.
- **Recall doesn't depend on the thread count.**
- **Why not 8×:** not profiled. Only 4 of the 10 cores are fast ones, and the threads share memory bandwidth.
- An earlier session the same evening was discarded: a virtual machine was using about 2.6 cores, and 2 threads came out 2.05× faster than 1. It is not committed.
