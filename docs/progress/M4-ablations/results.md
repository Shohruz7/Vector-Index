# M4: results

No citable numbers yet. M4a built the tooling; M4b's three SIFT1M sessions on the Mac all failed the drift check and are **indicative only**. The citable ablation runs on AWS in M12 (same grid, Linux, pinned core).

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

## M4b: SIFT1M ablation on the Mac (indicative, not citable)
Apple M5, macOS, scalar kernels, AC power, Low Power Mode off, M 16, efC 200, single thread. All three files written by `sweep.py`, committed unedited:

| Session | File | Drift (limit 0.10) |
|---|---|---|
| Single pass | `bench/results/sweep-sift1m-sift1m-ablation-20261211-ca4f4dc.json` | 1.069 (FAISS 51,617 → 24,946 QPS) |
| Single pass, `--fresh` | `bench/results/sweep-sift1m-sift1m-ablation-20261211-ca4f4dc-r2.json` | 0.686 (vindex 15,021 → 25,330) |
| 3 round-robin rounds | `bench/results/sweep-sift1m-sift1m-ablation-20261212-76c68eb.json` | 1.033 (vindex 23,611 → 47,999) |

The machine's speed changed by up to 2× within every session, consistent with macOS moving the run between performance and efficiency cores (QoS is only a hint here). The round-robin session pairs each variant with the same round's default; two of its three rounds agree tightly, one does not.

**Round-robin session, median of the three same-round ratios** (from `analyze.py --ablation bench/results/sweep-sift1m-sift1m-ablation-20261212-76c68eb.json`; ranges are across ef 32–128):

| Variant | Search QPS vs default | Build time vs default | Links MiB |
|---|---|---|---|
| default (flat, generation, no prefetch) | 1.00 (20,764 QPS at ef 32) | 1.00 (193.2 s) | 136.4 |
| nested lists | 0.875–0.894 | 1.13× | 133.3 |
| `unordered_set` visited | 0.754–0.768 | 1.40× | 136.4 |
| bitset visited | 1.006–1.029 | 1.00× | 136.4 |
| prefetch next neighbour | 1.062–1.078 | 0.95× | 136.4 |
| prefetch all neighbours | 1.156–1.197 | 0.88× | 136.4 |

What holds regardless of timing noise:
- **Identical results:** every vindex run in each session (7 in the single-pass sessions, 18 in the round-robin one) returned the same ids at every `ef`; recall 0.9036, 0.9431, 0.9633, 0.9814, 0.9891 at ef 32, 48, 64, 96, 128.
- **Work per query vs FAISS** (deterministic counters, same session): at ef 48, vindex 1,004.5 distances at recall 0.9431, FAISS 1,032.2 at 0.9486; within 4% at every `ef` (vindex also counts the entry point). FAISS's M3b lead is therefore not from doing less work; per-distance cost (SIMD, M5) is the likely cause, to be confirmed.

Indicative reading: the M2 defaults beat the simple variants; bitset is a wash; prefetching all neighbours looks like a 15–20% search and 12% build win. **Defaults unchanged** until the AWS run confirms it.
