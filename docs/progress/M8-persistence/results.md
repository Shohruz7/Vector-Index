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

# M8b: results

## Start-up on SIFT1M
Source: [`bench/results/startup-sift1m-20261225-1ebbf82.json`](../../../bench/results/startup-sift1m-20261225-1ebbf82.json) (`bench/startup.py`, commit 1ebbf82, Apple M5, on AC power). **Indicative, not citable:** one Mac session with no drift check.

M 16, ef_construction 200, 1M vectors, k = 10, ef = 64, re-rank depth 50 for int8. Medians of 3 samples, each in a new process, in seconds.

| File | Cache | Opened with | Open | First result | First 1,000 queries | Open + 1,000 queries | Page faults: open | Page faults: queries | QPS afterwards |
|---|---|---|---|---|---|---|---|---|---|
| f32 | cold | `load` | 1.160 | 1.160 | 0.094 | 1.251 | 40,384 | 1 | 11,783 |
| f32 | cold | `open_mmap` | 0.468 | 0.578 | 1.013 | 1.479 | 9,135 | 31,248 | 11,734 |
| f32 | warm | `load` | 0.635 | 0.635 | 0.086 | 0.722 | 0 | 0 | 11,829 |
| f32 | warm | `open_mmap` | 0.320 | 0.321 | 0.100 | 0.420 | 0 | 0 | 11,915 |
| int8 | cold | `load` | 1.468 | 1.468 | 0.047 | 1.516 | 48,197 | 1 | 24,830 |
| int8 | cold | `open_mmap` | 0.600 | 0.606 | 0.979 | 1.579 | 16,947 | 23,695 | 24,847 |
| int8 | warm | `load` | 0.665 | 0.665 | 0.042 | 0.708 | 0 | 0 | 24,130 |
| int8 | warm | `open_mmap` | 0.390 | 0.390 | 0.057 | 0.445 | 0 | 0 | 24,609 |

- **What `open_mmap()` gains:** the first result comes sooner, cold and warm.
- **What it costs:** after a cold start the first 1,000 queries wait for the disk. Counting them, a cold `load()` finished first for f32 and slightly first for int8. Once the file is in memory, `open_mmap()` stays ahead.
- **It is not a start in milliseconds:** the links are still read and checked. This is what ADR 0007 expected.
- **Speed afterwards is the same** either way, and every start had the recall of the build (0.9633 for f32, 0.9632 for int8).
- **How the cache was emptied:** `sudo purge` before every cold sample; before a warm one the script read the file. The page faults confirm both: a cold f32 `load()` faulted in the whole file (40,384 pages of 16 KB), a warm one nothing. `purge` also evicts the benchmark program's own code, so cold times include reading that.
- `blocks_read` is 0 in every sample: macOS doesn't count these reads there.
- The int8 QPS of the run that built the index (15,154) is a single sample taken right after `quantize()`. Don't compare it with the table.

| File | Bytes | Time to save |
|---|---|---|
| f32 | 661,559,104 | 0.42 s |
| int8 (codes, and the f32 rows for re-ranking) | 789,559,104 | 0.49 s |

An int8 file is larger than an f32 one. "4×" is about memory.

## Checks, on the code of commit 49e5fd8
| Check | Where | Result |
|---|---|---|
| All tests: ASan + UBSan, Release, ThreadSanitizer | Mac | 445 of 445 in each (AVX2 and AVX-512 cases skip on ARM) |
| Python tests | Mac | 84 of 84 |
| Benchmark script tests | Mac | 315 pass, 1 skipped |
| Lint | Mac | clean |
| Persistence and quantization tests, ASan + UBSan | Linux ARM container, gcc | 167 of 167, with the ASan option CI uses for this compiler |
| 10-minute fuzz run, `open_mmap()` and `load()` | Linux ARM container, clang 18 | 683,422 inputs, no findings |
| Callgrind gate against `main` (limit +5%), commit a6fe667, before the review fixes | Linux ARM container | insert -0.01%, search +0.07% |

CI on PR #22, commit dfead6e: all jobs pass, among them `test` on x86 and ARM with gcc and clang, TSan, the fuzz job, lint and the siftsmall start-up smoke run. The callgrind gate on x86 (limit +5%) reports insert -0.00% and search +2.03%. In the ARM container, search was +0.07%.
