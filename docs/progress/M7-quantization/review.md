# M7: review notes

## Read closely
1. **`IndexCore::quantize` and `search_codes`** (`src/index_core.hpp`). The order of the steps is the exception guarantee: the file is written after every allocation, and the commit is two `noexcept` moves.
2. **`MappedRows::spill` and `NewFile`** (`src/persist/mapped_rows.cpp`). After `quantize()` the only f32 copy is this unlinked mapping.
3. **`ScalarQuantizer::train`** (`src/quant/scalar_quantizer.cpp`). Why L2 has an offset and dot products don't.

## Reviewer findings (subagent, 2026-12-23)
No correctness bug found in the mapping, the exception guarantee, the locking, the kernel bounds or the templated read path.

| Severity | Finding | What happened |
|---|---|---|
| blocking | SIFT1M table and write-up missing; `origin/main` not merged | `results.md` added with the table pending; merged |
| should | macOS `resident_size` may not show what `quantize()` freed | `footprint_bytes` (`phys_footprint`) recorded too |
| should | no test of which candidates a partial re-rank returns | `QuantizedIndex.PartialRerankReordersTheBestCodeCandidates` |
| nit | L2 offset rounded to float could clamp one end | stored as double, with a test |
| nit | a killed run could leave a scratch file in `bench/results/` | added to `.gitignore` |
| nit | out-of-memory path of `quantize()` untested | said so in `summary.md` |

## Known limits
- Building still needs full f32 memory; a quantized index can't grow.
- A disk read error during re-rank is a `SIGBUS`, not an exception. A cold page cache can cost up to `rerank_k` reads per query.
- A scratch path on a `tmpfs` saves no memory.
- `label_to_id_` stays allocated, so process memory falls by less than the vector bytes.
- On a quantized index the 3-argument `search()` returns approximate distances.

## Later
- M10: bind `quantize` and `rerank_k` (the signatures to bind are in `index.hpp`).
- M8: save the codes, scale and offset; the scratch file is not the on-disk format.
- NEON `sdot` and AVX-512 VNNI, if the int8 kernel turns out to be the bottleneck.
