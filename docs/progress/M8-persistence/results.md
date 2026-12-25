# M8a: results

Checks run locally on 2026-12-24. There are no benchmark numbers yet: file sizes and start-up times are M8b.

## Tests, on commit ef9a276 unless noted
| Check | Where | Result |
|---|---|---|
| All tests, ASan + UBSan | Mac, AppleClang | 402 of 402 (AVX2 and AVX-512 cases skip on ARM) |
| All tests, Release | Mac | 402 of 402 (same skips) |
| All tests, ThreadSanitizer | Mac | 402 of 402 (same skips) |
| Python tests | Mac | 71 of 71 |
| Lint: clang-tidy, clang-format, ruff | Mac | clean |
| Persistence and quantization tests, ASan + UBSan | Linux ARM container, gcc | 125 of 125, with the ASan option CI uses for this compiler |
| Damage, crash, fixture and concurrency tests, Release library | Linux x86 container, gcc, emulated | 9 of 9 |

CI on PR #21, commit 56a89c3: all jobs pass, among them `test` on x86 and ARM with gcc and clang, TSan, the fuzz job and lint. The callgrind gate (limit +5%) reports insert -0.00% and search -2.17%. The search code didn't change, so read the search figure as noise in code layout, not as a speed-up.

After save and load, siftsmall gives the same graph digest, the same results and recall@10 0.969 (`RecallHnswSiftsmall`).

## Fuzzing `Index::load`
libFuzzer with ASan and UBSan, asserts on, clang 18 in an Ubuntu 24.04 ARM container.

| Run | Inputs | Findings |
|---|---|---|
| 10 minutes, commit da3ad78's loader (before the review fixes) | 1,425,684 | none |
| 10 minutes, commit ef9a276 (final code) | 1,811,788 | none |

Does it get past the checksums? Checks were removed on purpose in a copy, on the loader before the review fixes:

| Removed check | Found? |
|---|---|
| Neighbour id in range and linked | yes, within seconds |
| Neighbour has this layer | yes, within the 60-second run |
| Duplicate neighbour | **no**, not in 217,099 inputs (101 s) |

The inputs it kept do include files with a duplicate neighbour, which the real loader rejects, but without that check none of them led to a failure. `BadStructure.IsRejected` tests the check directly for layer 0 and an upper layer.
