# M4a: results

M4a builds the ablation tooling; it produces **no citable numbers**. The citable SIFT1M ablation is M4b.

## Smoke session (siftsmall, Apple M5, macOS, scalar kernels, on battery, Low Power Mode off)
File (scratch, not committed): `/private/tmp/claude-501/s/918097887141/scratchpad/abl-smoke-1/out/sweep-siftsmall-siftsmall-ablation-smoke-20261211-aeafebc.json`. Grid `siftsmall-ablation-smoke`, commit aeafebc, drift 0.014. Not citable (battery).

- All six variants returned identical ids at ef 16 and 64 (the merge check passed); recall 0.969 and 0.996.
- `links_bytes`: 1,426,288 for every flat variant, 1,198,244 for nested (nested vectors hold only used slots; flat reserves M0 slots per node).
- Mean work per query (deterministic counts, not timing):

| Library | ef | Recall | Distances | Visited | Hops |
|---|---|---|---|---|---|
| vindex | 16 | 0.9690 | 272.3 | 223.9 | 24.8 |
| vindex | 64 | 0.9960 | 671.5 | 623.2 | 71.8 |
| FAISS | 16 | 0.9640 | 277.7 | — | 23.9 |
| FAISS | 64 | 0.9960 | 685.4 | — | 71.0 |

At siftsmall scale both do about the same work per query, which points at per-distance cost (SIMD) for FAISS's M3b lead. M4b checks this on SIFT1M.

QPS ratios from this run are not reported: a 10K smoke run on battery says nothing about relative speed.

## Verification (local, commit 212fbf5)
- `make lint`: pass (523 s, up from about 297 s before M4: the extra graph and index-core instantiations).
- `make test` (ASan/UBSan + Release) and `make test-tsan`: 169/169 each.
- `bench/`: ruff clean, pytest 171 passed.
