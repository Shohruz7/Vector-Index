# M3: results

## M3b: SIFT1M, all four libraries (citable)
**File:** `bench/results/sweep-sift1m-sift1m-full-20261210-bb0dddc.json` (written by `sweep.py`, committed unedited). Every number in this section is copied from it or from `analyze.py`'s output for it.

**Machine and session:** Apple M5 (10 hardware threads), macOS Darwin 25.6.0, arm64, one thread, QoS user-interactive (macOS can't pin). Commit bb0dddc, clean tree, AC power, one invocation (no resumes). Grid `sift1m-full`: M {12, 16, 32} × efC {100, 200, 400} × ef {10 … 400}, 3 runs of ≥ 1 s each. Drift max change 0.043 (threshold 0.10). Total 26,703 s (units 26,642 s). `analyze.py` finds it citable.

**Kernels:** vindex is scalar (`-O3 -g -DNDEBUG`, no `-march=native`). hnswlib shipped is `-O3 -march=native`, but hnswlib has no NEON code, so on ARM both builds run its scalar loop. FAISS is the `faiss-cpu` wheel.

### QPS at recall@10 = 0.95 (each library's frontier over all 9 builds)
| Library | QPS @ 0.95 (interpolated) | Bracketing points (recall) | Fastest measured ≥ 0.95 | p50 / p99 latency there |
|---|---|---|---|---|
| **vindex** | **6,191** | M16 efC400 ef48 (0.9455) – M32 efC400 ef32 (0.9505) | 6,154 at 0.9505 | 163.6 / 250.9 µs |
| hnswlib shipped | 3,493 | M12 efC400 ef64 (0.9462) – M32 efC400 ef32 (0.9507) | 3,461 at 0.9507 | 292.1 / 452.0 µs |
| hnswlib portable (M16 efC200 only) | 3,526 | M16 efC200 ef48 (0.9432) – ef64 (0.9633) | 3,052 at 0.9633 | — |
| FAISS | 7,210 | M32 efC400 ef32 (0.9488) – M16 efC400 ef48 (0.9522) | 6,896 at 0.9522 | 155.3 / 213.7 µs |

- **vindex / hnswlib shipped = 1.77×** (headline ratio, ADR 0010). Portable ran only its reference build on ARM (Amendment 1), so it has no ratio.
- FAISS is 1.16× faster than vindex at 0.95 (7,210 / 6,191). Reference only, not part of the headline.
- Plots: `docs/img/sweep-sift1m-sift1m-full-20261210-bb0dddc-frontier.png`, `docs/img/sweep-sift1m-sift1m-full-20261210-bb0dddc-m16-efc200.png`.

### Same build for everyone: M = 16, efC = 200 (answers M2 open question 2)
| ef | vindex recall / QPS | hnswlib shipped recall / QPS | FAISS recall / QPS |
|---|---|---|---|
| 16 | 0.8018 / 14,497 | 0.8015 / 8,339 | 0.8076 / 16,915 |
| 32 | 0.9036 / 9,431 | 0.9035 / 5,340 | 0.9108 / 10,000 |
| 48 | 0.9431 / 6,736 | 0.9432 / 3,890 | 0.9486 / 7,118 |
| 64 | 0.9633 / 5,461 | 0.9633 / 3,063 | 0.9675 / 5,389 |
| 128 | 0.9891 / 2,972 | 0.9893 / 1,736 | 0.9904 / 2,830 |
| 400 | 0.9988 / 1,157 | 0.9987 / 661 | 0.9988 / 916 |

- **The pinned reachability links (ADR 0012) cost no measurable recall.** At M16 efC200, vindex's recall is within 0.0007 of hnswlib's at every ef (largest gap +0.0006 at ef 10; at ef 96 it is −0.0004). Across all 9 builds the gap runs from −0.0014 to +0.0022, largest at ef 10, with no consistent sign.
- FAISS reaches slightly higher recall at the same ef (0.00003–0.0076 above vindex at M16 efC200); its graph construction differs in details. That's why the comparison is made at equal recall, not equal ef.

### Build time and parent fallbacks (answers M2 open question 1)
| Build | vindex | hnswlib shipped | FAISS |
|---|---|---|---|
| M12 efC100 | 199.9 s | 346.7 s | 216.6 s |
| M16 efC200 | 421.5 s | 740.7 s | 455.4 s |
| M32 efC400 | 1,021.7 s | 1,830.1 s | 1,050.3 s |

- **Parent fallbacks: 0 in all 9 vindex builds at 1M.** The O(n·d) fallback scan (ADR 0012) never ran; no amendment needed.

### Recall definitions and stability
- Tie-aware recall is 0.00055–0.00097 above id recall on every point (SIFT1M's ground truth has near-ties). Id recall stays the headline.
- 3 points are marked unstable (spread > 10% after 2 reruns): vindex M12 efC100 ef16 (15.0%) and ef96 (10.7%), FAISS M32 efC400 ef24 (11.4%). None is a bracketing point.

### How to read these numbers
- **This is a Mac result, with scalar kernels.** hnswlib has no ARM SIMD, so its distance loop is a serial add chain; ours keeps 8 partial sums. Much of the 1.77× is that loop, not the graph. On x86 (M12) hnswlib uses AVX/AVX-512 and we stay scalar until M5, so expect a very different ratio there.
- **Low Power Mode was not recorded** (the field was added in M4). It was on during the M4 probes, set for both AC and battery, so it was probably on here too: absolute QPS may be low. It likely affected every library similarly (one session, stable conditions: drift 0.043), but that was not measured. From M4 on it is recorded, and a session with it on is not citable.
- macOS can only hint the scheduler (QoS), not pin. Nothing in the session suggests a move to the efficiency cores (3.1–3.7× slower in the M3 probes, `docs/tasks/M3.md` risk 4): drift was 0.043 and only 3 of 308 points exceeded a 10% spread.
- Single thread, k = 10, L2, SIFT1M only. No GloVe yet.

---

## M3a: smoke runs (not citable)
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
