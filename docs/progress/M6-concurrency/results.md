# M6: results

**No results file yet.** The numbers here are scratch measurements on siftsmall (Apple M5, AC power, 2026-12-23), indicative only and not citable.

## Single-thread cost of being thread-safe
| | Before M6 (62a88e9) | After | Change |
|---|---|---|---|
| Insert, instructions (callgrind, arm64 container) | 5,721,078,231 | 5,751,391,946 | +0.53% |
| Search, instructions | 25,071,257 | 25,725,534 | +2.61% |
| Build time, median of 9 | 0.4835 s | 0.4871 s | +0.7% |
| Search time at ef 64, median of 9 | 17.50 µs | 17.73 µs | +1.3% |

The single-thread graph is identical (pinned digest) on the Mac and on Linux x86 and ARM.

## Recall of parallel builds (25 builds each, recall@10)
| Build | ef 10 min / mean / max | ef 16 min / mean / max | ef 64 min / mean / max |
|---|---|---|---|
| 1 thread, a different seed each time | 0.927 / 0.9354 / 0.942 | 0.953 / 0.9665 / 0.971 | 0.986 / 0.9958 / 0.998 |
| 2 threads | 0.935 / 0.9350 / 0.935 | 0.969 / 0.9690 / 0.969 | 0.996 / 0.9960 / 0.996 |
| 4 threads | 0.933 / 0.9352 / 0.938 | 0.968 / 0.9688 / 0.971 | 0.996 / 0.9960 / 0.996 |
| 8 threads | 0.926 / 0.9339 / 0.941 | 0.964 / 0.9684 / 0.971 | 0.996 / 0.9960 / 0.996 |

Building in parallel moves recall less than changing the seed does.

## Do the tests catch real bugs?
Six deliberate bugs were each put into a copy of the code, and the concurrency tests failed for all six: no link lock, unlinked nodes allowed as parents, child edges not protected, non-atomic child slots, entry point overwritten, and own lists written after publishing.

## Build speedup
Not measured on SIFT1M yet (needs approval).
