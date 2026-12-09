# Benchmarks: Vector-Index

Methodology and results. Every number here is copied from a file in `bench/results/`. The schema is in `bench/SCHEMA.md`.

## Method (so far)
- `vindex-bench` (C++) and `bench/run.py` (Python: hnswlib) write the same results schema.
- QPS comes from a batch pass and latency (p50/p99) from a separate per-query pass, on both sides. QPS excludes loading and build. Single thread unless `config.threads` says otherwise. Warmup 1, then 3 runs; the median is reported and every sample is kept.
- Recall@k is id-based against the dataset's provided ground truth. Libraries are compared **at equal recall**.

## M1 baselines (Apple M5, local)
| What | Key numbers | File |
|---|---|---|
| Brute force SIFT1M, 1 thread | 58.95 QPS, recall@10 0.99944 (ties in GT, 0 errors) | `bench/results/bruteforce-sift1m-t1-20261209-1461ad9.json` |
| Brute force SIFT1M, 10 threads | 84.62 QPS (1.43× of 1 thread; cause not yet measured) | `bench/results/bruteforce-sift1m-t10-20261209-e8ea361.json` |
| hnswlib siftsmall M=16 efC=200 | ef=16: recall 0.968 @ 41222 QPS; ef=128: recall 1.000 @ 8670 QPS | `bench/results/hnswlib-siftsmall-20261209-e8ea361.json` |

Full tables and caveats: `docs/progress/M1-loaders-bruteforce/results.md`.
