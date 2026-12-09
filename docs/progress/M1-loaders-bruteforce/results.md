# M1: results

Machine: **Apple M5** (4 performance + 6 efficiency cores), macOS (Darwin 25.6.0), Apple clang 21.0.0, Release (`-O3`). Every number is copied from the file named next to it (values truncated for display; full precision is in the file). Local laptop run, not the §8.1 cloud hosts.

## Brute force, SIFT1M (1M × 128, 10K queries, k = 10)
| Threads | QPS (median of 3) | Samples | Latency p50 / p99 | Recall@10 vs. TEXMEX GT | File |
|---|---|---|---|---|---|
| 1 | **58.95** | 63.28, 58.95, 55.27 | 15754 µs / 34508 µs | 0.99944 | `bench/results/bruteforce-sift1m-t1-20261209-1461ad9.json` |
| 10 | **84.62** | 84.62, 63.23, 86.97 | — (batch timed) | 0.99944 | `bench/results/bruteforce-sift1m-t10-20261209-e8ea361.json` |

- **Recall 0.99944, not 1.0, is ground-truth ties, not a bug.** 137 queries have an exact distance tie at rank 10, because SIFT1M has duplicate base vectors. In all 56 queries whose ids differ from the TEXMEX ground truth, the top-10 *distances* are identical: 0 real errors. Reproduce with `cd bench && uv run python verify_ground_truth.py --dataset sift1m`. siftsmall has no ties and gets exactly 1.0 (a CI test).
- **Ten threads give only ~1.43× one thread. The cause is not measured yet.** Two hypotheses:
  1. Memory bandwidth: each query streams the whole 512 MB base, about 84 × 0.5 GB ≈ 43 GB/s at 10 threads.
  2. Core asymmetry: the M5 has 4 performance + 6 efficiency cores, and brute force gives each thread an equal, contiguous block of queries, so the batch waits for the slowest core.

  Neither matters for an oracle. Logged under Later to measure (thread sweep 1–4 vs. 5–10).
- **The single-thread p99 is about 2× p50,** and samples range 55–63 QPS. macOS can schedule the thread on an efficiency core, and there's no `taskset` pinning on macOS. Treat laptop latency tails as noisy.
- **The t1 file was produced before a review fix to the timing method** (`config.timing: "per-query"`). Its QPS came from the per-query loop: one timer pair and two small allocations per query on top of a ~16 ms scan, which is negligible here. Since the fix, QPS comes from a separate batch pass and latency from its own per-query pass, the same method as the hnswlib harness. That matters for HNSW-speed queries in M3.
- `bruteforce-sift1m-t10-20261209-1461ad9.json` (83.80 QPS) is a **dirty-tree run**: `bench/pyproject.toml` was edited mid-session, though the C++ binary was identical. It's kept for the record and not cited.

## hnswlib baseline, siftsmall (10K × 128, 100 queries, k = 10, M = 16, ef_construction = 200, 1 thread)
File: `bench/results/hnswlib-siftsmall-20261209-e8ea361.json`. hnswlib 0.8.0 (built from sdist, which compiles with `-march=native`), numpy 2.5.5. Build: 1.88 s.

| ef_search | Recall@10 | QPS (median) | p50 / p99 (µs, includes Python call) |
|---|---|---|---|
| 10 | 0.934 | 62635 | 17.2 / 30.6 |
| 16 | 0.968 | 41222 | 24.2 / 38.7 |
| 24 | 0.987 | 33650 | 30.3 / 43.2 |
| 32 | 0.994 | 26531 | 39.9 / 51.9 |
| 48 | 0.996 | 18971 | 54.5 / 76.0 |
| 64 | 0.997 | 15284 | 68.6 / 89.2 |
| 96 | 0.998 | 11047 | 97.2 / 126.7 |
| 128 | 1.000 | 8670 | 118.9 / 158.8 |
| 192 | 1.000 | 6391 | 165.1 / 209.0 |
| 256 | 1.000 | 5109 | 206.9 / 259.2 |
| 400 | 1.000 | 3564 | 290.2 / 609.2 |

This is the M2/M3 target curve on siftsmall. Compare at **equal recall**, never at equal ef.

## Provenance: commit hashes in the results files
Before the first push, the branch was rewritten to drop commit-message trailers. **Only the messages changed; every source tree is identical.** The results files keep the hashes they were measured at. Map them like this:

| Hash in results files | Pushed commit | Source tree (identical for both) |
|---|---|---|
| `1461ad9` | `157c314` | `fb4585279e5fd5558b3366261b46e54af7d6364e` |
| `e8ea361` | `41293d0` | `d4101ac32ee3cf9808532413ee1dfc014782b75f` |

Check: `git rev-parse 157c314^{tree}` prints the tree hash above.
