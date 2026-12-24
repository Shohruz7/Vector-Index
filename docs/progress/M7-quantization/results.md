# M7: results

**No benchmark has been run.** There is no `bench/results/` file for M7, so there is no memory, QPS or recall claim for SIFT1M, and nothing here may go in the README or the resume.

## Runs still needed (each needs approval and a quiet machine)

| Run | Command | Fills |
|---|---|---|
| SIFT1M int8 (SPEC §12.3) | `make release && build/release/vindex-bench --dataset sift1m --algorithm hnsw --quant int8 --rerank-k 0,20,50,100` | the tables below |
| int8 kernel micro-benchmarks | `make bench-kernels` | `l2_sq_i8` / `dot_i8` against f32 |

Report QPS only at equal recall, labelled Apple M5 and indicative, with a warm page cache.

## SIFT1M memory: pending

| | f32 | int8 |
|---|---|---|
| Vector bytes on the heap | pending | pending |
| Code bytes | pending | pending |
| Link bytes | pending | pending |
| Scratch file bytes | pending | pending |
| Resident / footprint | pending | pending |

The write-up must say "4× smaller vector storage" and give the total-index ratio beside it. The vector-storage figure follows from the row sizes (128 dims: 512 B f32, 128 B int8); the total-index ratio must come from the run.

## SIFT1M recall@10 at fixed ef: pending

| f32 | int8 | int8 + re-rank 20 | 50 | 100 |
|---|---|---|---|---|
| pending | pending | pending | pending | pending |

## siftsmall (tests, not a benchmark)
`tests/recall_hnsw_siftsmall_test.cpp` (release build) prints the curves and asserts, on one graph (M 16, efC 200, seed 100):
- int8 without re-rank at `ef = 64`: recall@10 at least 0.97, and the true top 10 inside the top 50 at least 0.99;
- int8 with `rerank_k = 50`: within 0.005 of f32 at `ef` 64 and 128.

Both passed on the Mac (Apple M5) on 2026-12-23.
