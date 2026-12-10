# M3a: results

M3a builds the harness; it produces **no citable numbers**. Every run below is a smoke test on siftsmall, written to scratch directories, never to `bench/results/`. They show the harness works, nothing about relative speed.

## Smoke sessions (Apple M5, macOS, scalar kernels, on battery)
| Session | Drift max change | Citable? | Note |
|---|---|---|---|
| ef {16, 64}, commit e308e4d | 0.025 | no (dirty tree, smoke) | all four libraries, 26 s total, resume skipped all 12 units |
| ef {10, 16, 64}, commit e8e5d76 | 0.556 (flagged) | no | hnswlib-portable's end-of-session run slowed 1.7× (build 1.84 s → 3.05 s; samples spread 26.5% after 2 reruns, marked unstable). On battery at 35%, most likely moved to an efficiency core. The drift check caught it as designed. |

- `vindex-bench` on siftsmall (M16, efC200, seed 100): recall@10 = 0.969 at ef 16, same as the M2 test; `build_stats` 0 parent fallbacks, levels `[9402, 560, 33, 4, 1]`.
- Tie-aware recall equalled id recall on every smoke point (siftsmall's ground truth has no ties that matter at k = 10); the only differences were the last-digit rounding of vindex-bench's float average (0.9350000000000004 vs 0.935).

| ef {10, 16, 64}, commit 365caf3 + review fixes | 0.010 | no (dirty tree, battery) | sweep built `vindex-bench` itself; hnswlib shipped flags observed as `-O3 -march=native` on Apple M5 |

## Verification
- `bench/` pytest: 134 passed. C++: see the final run below.
