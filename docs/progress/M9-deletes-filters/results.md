# M9a: results

No benchmark was run and no timing is recorded.

## Recall and work after removals (siftsmall)
Printed by the test `RecallHnswSiftsmall.RemovalsAndCompactionKeepRecall` (`tests/recall_hnsw_siftsmall_test.cpp`): 10,000 vectors, 100 queries, M 16, efC 200, seed 100, built on one thread, so it prints the same on every run. Recall is against brute force over the live vectors. "Distances" is the mean number of distance computations per query, not a time.

| Index | recall@10, ef 16 | ef 32 | ef 64 | distances, ef 16 | ef 32 | ef 64 |
|---|---|---|---|---|---|---|
| nothing removed | 0.969 | 0.993 | 0.996 | 272 | 423 | 671 |
| 10% removed | 0.974 | 0.995 | 0.997 | 287 | 450 | 715 |
| 10% removed, compacted | 0.975 | 0.994 | 0.997 | 270 | 417 | 660 |
| 20% removed | 0.980 | 0.997 | 0.998 | 309 | 489 | 774 |
| 20% removed, compacted | 0.977 | 0.996 | 0.999 | 263 | 410 | 644 |
| 50% removed | 0.991 | 0.999 | 0.999 | 422 | 665 | 1039 |
| 50% removed, compacted | 0.970 | 0.995 | 1.000 | 253 | 383 | 585 |
| second half added after the first was removed | 0.983 | 0.996 | 0.997 | 457 | 735 | 1149 |
| second half alone | 0.980 | 0.996 | 0.999 | 240 | 360 | 544 |

- **Removals cost work, not recall.** At `ef = 64`, a search does 1.20 times the distances of a compacted index with 20% removed, and 1.78 times with 50% removed.
- **New vectors on top of removed ones** keep their recall within 0.002 of a fresh build, at about twice the work.
- The compacted graph has the same digest as a fresh build of the live vectors at 10%, 20% and 50%.
- Random removals only. Removing a whole region of the space would make searches there cross more removed vectors; that was not measured.

## Instruction counts (callgrind)
`bench/perf_gate.py --base be01e66`, NEON kernels, Ubuntu 24.04 arm64 container on the Mac. No vector is removed in this workload.

| | before | after | change |
|---|---|---|---|
| insert | 5,477,434,699 | 5,476,111,682 | −0.02% |
| search | 25,466,975 | 24,715,039 | −2.95% |

The drop in search was not investigated; the likely cause is different inlining. With the AVX2 kernels, CI measured +0.01% for insert and +0.90% for search (PR #23, before the fix described below).

## Loader fuzzing
One minute of `vindex-fuzz-load` under ASan + UBSan (clang 18, Ubuntu 24.04 arm64 container), with version 1 and 2 seeds: 187,073 inputs, no findings. The target now also removes and compacts. The 10-minute run is nightly CI's.

## Stress test
`ConcurrencyStress.*` under ThreadSanitizer for 10 minutes on the Mac, with searches, adds, removes and re-adds on one index: 21,619 rounds and 7,241,499 searches, no reports. This was before the fix below. The nightly CI run on Linux is still open.

## Searches that came back short (found by CI)
The first CI run of PR #23 failed on Linux arm64 with GCC: a search in the stress test returned nothing, although hundreds of vectors were live. The search had chosen its results and was then paused while another thread removed them; the last check dropped them all.

Now a search that loses a result this way runs again. `ConcurrentRemove.ASearchThatLosesItsResultsSearchesAgain` reproduces it without timing, and the stress test requires all 10 results every time. After the fix, three copies of the stress test at once (more threads than cores, Release, 45 s each) made 12,230,016 searches, all complete.
