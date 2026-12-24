# M7: results

## SIFT1M, f32 against int8 (SPEC §12.3)
File: `bench/results/vindex-hnsw-sift1m-M16-efc200-int8-20261224-d3c3772.json`. Commit d3c3772, clean tree. Apple M5, macOS, NEON kernels, AC power, one thread, k = 10, M 16, efC 200, 10,000 queries, median of 3 runs, one graph for both.

**Indicative only.** One run on a laptop, not pinned, not a `sweep.py` session, so it is not citable under ADR 0010. Load average was about 2.9 at the start and end (macOS services and idle containers). The page cache was warm: the scratch file had just been written, so re-ranking cost no disk reads.

### Memory
**4× smaller vector storage** (512,000,000 to 128,000,000 B). The **total index** (vectors + links) is **2.40× smaller** (658,062,492 to 274,062,492 B), because the links don't shrink.

| Bytes | f32 | int8, after `quantize()` | int8, after the searches |
|---|---|---|---|
| f32 vectors on the heap | 512,000,000 | 0 | 0 |
| int8 codes | 0 | 128,000,000 | 128,000,000 |
| Links | 146,062,492 | 146,062,492 | 146,062,492 |
| Scratch file | 0 | 512,000,000 | 512,000,000 |
| Process footprint (macOS `phys_footprint`) | 741,819,304 | 869,909,512 | 361,301,072 |
| Process resident | 712,638,464 | 839,516,160 | 817,692,672 |
| of which file-backed | 1,130,496 | 1,146,880 | 513,146,880 |

- The footprint fell 2.05× once searching. Right after `quantize()` it was still higher than before; the freed pages had not been returned yet (the cause was not investigated).
- **Resident memory did not fall.** Re-ranking 10,000 queries at every depth touched the whole mapped file (513 MB file-backed). The system can drop those pages under pressure, but then re-ranking reads from disk, which was not measured.

### Recall@10 at fixed ef

| ef | f32 | int8, no re-rank | re-rank 20 | re-rank 50 | re-rank 100 |
|---|---|---|---|---|---|
| 10 | 0.70967 | 0.70719 | 0.83845 | 0.94606 | 0.98272 |
| 16 | 0.80182 | 0.79715 | 0.83845 | 0.94606 | 0.98272 |
| 24 | 0.86606 | 0.86002 | 0.86611 | 0.94606 | 0.98272 |
| 32 | 0.90356 | 0.89544 | 0.90311 | 0.94606 | 0.98272 |
| 48 | 0.94307 | 0.93273 | 0.94282 | 0.94606 | 0.98272 |
| 64 | 0.96330 | 0.95114 | 0.96323 | 0.96323 | 0.98272 |
| 96 | 0.98143 | 0.96738 | 0.98135 | 0.98135 | 0.98272 |
| 128 | 0.98908 | 0.97394 | 0.98898 | 0.98898 | 0.98898 |
| 192 | 0.99516 | 0.97913 | 0.99518 | 0.99518 | 0.99518 |
| 256 | 0.99735 | 0.98084 | 0.99722 | 0.99722 | 0.99722 |
| 400 | 0.99878 | 0.98218 | 0.99882 | 0.99882 | 0.99882 |

The search list is `max(ef, k, rerank_k)`, so below `ef = rerank_k` a row shows a larger list than its `ef`.
- Without re-ranking, int8 stops at 0.98218 (`ef = 400`); f32 reaches 0.99878.
- With `rerank_k = 20`, int8 is within 0.001 of f32 from `ef = 48` up. `rerank_k = 50` and 100 add nothing from `ef = 128` up.

### QPS at equal recall
Interpolated in (recall, log10 QPS) between frontier points with `bench/analyze.py`'s `qps_at`, never extrapolated.

| recall@10 | f32 | int8, best depth | ratio |
|---|---|---|---|
| 0.95 | 13,822 | 27,942 (between `rr 50, ef 10` and `rr 20, ef 64`) | 2.02× |
| 0.99 | 6,274 | 13,064 (`rr 20`, `ef` 128 to 192) | 2.08× |

Two points are marked `unstable` in the file (`rr 0, ef 96` and `rr 50, ef 16`); neither is used above. `quantize()` took 0.27 s; the build took 196 s.

## Not measured
- `make bench-kernels` (int8 against f32 kernels).
- x86, a cold page cache, or memory pressure.
- Any dataset but SIFT1M at this size (GloVe has only the brute-force probe in ADR 0004).

## siftsmall (tests, not a benchmark)
`tests/recall_hnsw_siftsmall_test.cpp` asserts, on one graph: int8 without re-rank at `ef = 64` has recall@10 at least 0.97 and the true top 10 inside the top 50 at least 0.99; int8 with `rerank_k = 50` is within 0.005 of f32 at `ef` 64 and 128.
