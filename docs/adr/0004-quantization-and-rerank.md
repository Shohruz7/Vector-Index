# 0004. Quantization: one global int8 scale, symmetric distances, exact re-rank

Status: accepted
Date: 2026-12-23 (accepted 2026-12-23)

## Context
Vectors are the largest part of the index: 512 MB of f32 for SIFT1M, against 146 MB of neighbour links (`bench/results/vindex-hnsw-sift1m-M16-efc200-20261223-d0b1b3e.json`). The project wants to show 4× smaller vector storage (SPEC §2) without losing recall. This ADR decides how floats become int8, which distance the graph search uses, when conversion happens, and how recall is recovered.

Constraints:
- SPEC §6.3 originally asked for a scale per dimension **and** symmetric int8 distances. An integer kernel weights every dimension equally, so with different scales it no longer computes L2. One of the two has to give.
- Kernels are written by hand for each target (ADR 0002), so each extra distance type costs several implementations.
- Results must separate the effect of the codes from the effect of a different graph.
- One developer. Persistence (M8) comes later and must store whatever this ADR adds.

Evidence: a scratch probe on 2026-12-23 (exact brute force over the codes, no timings, not citable). These are ceilings, because a graph search can also miss. SIFT1M and GloVe use the first 500 queries; GloVe is normalised.

| recall@10 | SIFT1M | GloVe-100 | SIFT1M, re-rank 20 | GloVe-100, re-rank 20 |
|---|---|---|---|---|
| Scale per dimension, plain int8×int8 | 0.8636 | 0.8650 | 0.9940 | 0.9920 |
| Scale per dimension, weighted by scale² | 0.9866 | 0.9738 | 1.0000 | 1.0000 |
| Scale per dimension, f32×int8 | 0.9892 | 0.9776 | 1.0000 | 1.0000 |
| One global scale, plain int8×int8 | 0.9824 | 0.9594 | 1.0000 | 0.9998 |

With re-rank 50 or 100, every row reaches 1.0000.

## Options
1. **One global scale, symmetric int8×int8.** The query is quantized too, and distances are plain integer sums.
   - Pros: simplest kernels, exact and testable for equality with scalar; two numbers to store.
   - Cons: lowest recall of the three valid methods before re-ranking; one outlier stretches the scale for every dimension.
   - Cost to switch later: moderate. New kernels and quantizer parameters, and a file format version bump after M8.
2. **Scale per dimension, asymmetric f32×int8.** The query stays f32, and the kernel decodes each code as it goes.
   - Pros: best recall without re-ranking; dimensions with different ranges are handled well.
   - Cons: float kernels that also load a scale and offset per dimension; no exact equality tests; a second set of kernels on every target.
   - Cost to switch later: low if added beside option 1.
3. **Scale per dimension, weighted int8×int8.** Each squared difference is multiplied by that dimension's scale².
   - Pros: keeps the SPEC's quantizer and stays correct.
   - Cons: the weights bring back float or wide-integer multiplies, so it loses the simple integer kernel and still has slightly lower recall than option 2.
   - Cost to switch later: moderate, as option 1.

## Decision
**Option 1**, accepted by the human on 2026-12-23. Re-ranking the top 20 closes nearly all of its recall gap, and it needs the fewest and simplest kernels. This changes SPEC §6.3, which now matches.

**Encoding**
- **L2:** map the data's min..max linearly to [-127, 127]. The offset cancels in `a - b`, so the integer distance times scale² approximates the real one.
- **Inner product and cosine:** divide by one scale taken from the largest absolute value, with no offset, so the integer dot product stays proportional to the real one. A second probe of this form (GloVe-100, first 300 queries) gave recall@10 of 0.947 for cosine and 0.9447 for inner product on the raw vectors, and 1.0000 with re-rank 20.
- Values outside the range (possible in queries) are clamped. If all values are equal, the scale is 1.
- Training uses every stored vector, not a sample: it is one pass over data already in memory.
- At most 33,286 dims, so that the largest L2 sum (254² per dimension) fits in an i32.

**Lifecycle**
- The graph is built on f32 as today. `quantize(path)` then trains, encodes, writes the f32 rows to a file at `path`, maps it read-only and frees the heap copy.
- The index is read-only afterwards: `add` and `add_batch` throw. Accepting new vectors would need them clamped to an old range, or everything re-encoded.
- If any step fails, the index stays as it was.
- A saved int8 index (M8, ADR 0007) holds the codes, scale, offset and f32 rows. After `Index::load()` the f32 rows stay mapped from the index file, which replaces the scratch file.
- `quantize()` needs the index to be otherwise unused, like a move. Searches afterwards run concurrently, since nothing changes.

**Re-rank**
- Search the codes with `max(ef, k, rerank_k)`, recompute the best `rerank_k` in f32 from the mapped file, and return the top `k` with exact distances.
- The caller chooses `rerank_k` on each search. 0 means no re-ranking and approximate distances.
- **Suggested depth: 5k** (50 for k = 10). 20 was almost enough in the probe; 50 leaves room for graph error. M7b measures 20, 50 and 100, and this line is amended if the results disagree.

## Consequences
- Easier:
  - int8 kernels are checked for exact equality with scalar;
  - f32 and int8 searches run on the same graph, so a recall difference comes only from the codes;
  - M8 stores two extra numbers and one code section.
- Harder:
  - building still needs the full f32 memory, so this doesn't help build an index larger than RAM;
  - an int8 index can't grow;
  - the f32 rows still take disk space, and a cold re-rank can cost up to `rerank_k` page reads;
  - row padding to 64 bytes reduces the saving at some sizes (3.5× at 100 dims, 3× at 96).
- Revisit if:
  - a dataset has outliers or very uneven dimensions and re-ranking doesn't recover its recall (first try clipping the range to a percentile, then option 2);
  - users need good recall with no f32 file at all (option 2);
  - users need to add vectors after quantizing.

## Interview angle
- **Q: Why re-rank after int8 search, and how did you pick the depth?**
  A: int8 rounding mostly swaps neighbours that are nearly the same distance away, so the true top 10 is still near the top of the list, just in the wrong order. Recomputing a short list exactly fixes that for a few extra distances. In a brute-force probe, 20 candidates recovered almost everything and 50 recovered all of it, and we then measured the depths through the real graph.
- **Q: Why one scale for all dimensions? Isn't a scale per dimension more precise?**
  A: It is more precise per value, but a plain integer kernel then adds up differences measured in different units. In the probe that cut SIFT1M recall from 0.98 to 0.86. Fixing it needs weights or decoding in the kernel, and re-ranking makes the gain almost disappear.
- **Q: You say 4× less memory. Is the index 4× smaller?**
  A: No. The vector storage is 4× smaller at 128 dims, but the graph links don't shrink, so the whole SIFT1M index is about 2.4× smaller by calculation. The f32 vectors also still exist on disk for re-ranking.
