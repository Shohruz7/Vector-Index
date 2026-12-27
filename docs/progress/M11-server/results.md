# M11a: results

Checks run locally on 2026-12-26. The start-up times are under "Faster opening"; write speed and recovery time belong to M11b.

| Check | Where | Result |
|---|---|---|
| All C++ tests: ASan + UBSan, Release | Mac | 602 of 602 in each (AVX2 and AVX-512 cases skip on ARM) |
| All C++ tests: ThreadSanitizer | Mac | 598 of 598, no report. The four out-of-memory tests aren't built there |
| All C++ tests: ThreadSanitizer, clang 18 with libstdc++ | Linux ARM container | 600 of 600, no report, after the fix below |
| All C++ tests, GCC 13 Release | Linux containers on the Mac | ARM: 604 of 604. x86, emulated: 605 of 605. The siftsmall recall tests skip there; they pass on the Mac |
| All C++ tests with `VINDEX_FORCE_SCALAR=1`, Release, without the kill tests | Mac | 597 of 597, before the last test changes |
| 10 minutes of fuzzing the log reader, clang 18, ASan + UBSan | Linux ARM container | 2,991,506 inputs, no findings |
| 10 minutes of fuzzing the index file, the same way | Linux ARM container | 860,015 inputs, no findings |
| Python tests | Mac | 110 passed |

## 200 kills
`VINDEX_CRASH_RUNS=200 vindex_tests --gtest_filter='CollectionCrash.*'`: a process with four writing threads gets `SIGKILL` at a random moment, again and again, up to 25 times per collection.

| Build | Acknowledged writes | Lost | While opening | While recovering | In a snapshot | In a compaction | Record cut short |
|---|---|---|---|---|---|---|---|
| Mac, ASan + UBSan | 567 | **0** | 42 | 62 | 20 | 42 | 44 |
| Mac, Release | 2,056 | **0** | 40 | 62 | 44 | 5 | 50 |
| Linux ARM container, GCC Release | 6,168 | **0** | 33 | 56 | 20 | 15 | 85 |

- The Mac rows include the faster checksums. The Linux row is from before them.
- "While recovering" counts extra kills, on top of the 200.
- **Say it as "killed process", not "power cut".** What a killed process wrote stays in the system's memory, so this test would pass without a single sync. The syncs are tested separately, with injected file calls.

## Breaking the rules on purpose
Nine rules of ADR 0015 were broken one at a time in a copy of the code, such as acknowledging without a sync, or keeping the log only back to the newest snapshot. The tests caught eight. The ninth, repeating a failed sync, got through until `AFailedSyncStopsWritesUntilReopened` was extended to check for it.

## Faster opening
**SIFT1M, seconds until the first result** (Mac, median of 3 [fastest to slowest]; indicative, like all Mac numbers):

| File | Opened with | File cached? | Before | After |
|---|---|---|---|---|
| f32 | `open_mmap()` | no | 0.578 [0.569 to 0.592] | **0.408** [0.394 to 0.452] |
| f32 | `load()` | no | 1.160 [1.157 to 1.280] | **0.974** [0.963 to 1.057] |
| f32 | `open_mmap()` | yes | 0.321 [0.320 to 0.364] | **0.143** [0.137 to 0.149] |
| f32 | `load()` | yes | 0.635 [0.634 to 0.646] | **0.302** [0.295 to 0.310] |
| int8 | `open_mmap()` | no | 0.606 [0.602 to 0.613] | **0.442** [0.431 to 0.460] |
| int8 | `load()` | no | 1.468 [1.421 to 1.507] | **1.081** [1.080 to 1.439] |
| int8 | `open_mmap()` | yes | 0.390 [0.382 to 0.402] | **0.163** [0.162 to 0.164] |
| int8 | `load()` | yes | 0.665 [0.664 to 0.671] | **0.296** [0.294 to 0.297] |

Before: `bench/results/startup-sift1m-20261225-1ebbf82.json`. After: `bench/results/startup-sift1m-20261226-23db630.json`.

- **The two runs are comparable:** same machine, on mains power, same recall, and nearly the same build time (194.7 and 193.5 s) and f32 search speed (11,743 and 12,063 queries per second). The int8 search speed in the build step differs a lot (15,154 and 24,646), so don't use it from either file.
- **Not perfectly quiet:** a browser, an editor and a few short AWS queries ran at the same time. They could only make the new times slower.
- **Three earlier attempts were not kept:** one while other programs compiled, one on battery, and one that wrote no result, most likely because a commit was made in the same checkout during the run. Benchmarks now run from a separate checkout.
- **Faster in a direct comparison.** The old and the new code opened the same SIFT1M files in turn, six times each: f32 and int8, `load()` and `open_mmap()`, cached and not. In all eight cases the slowest new sample beat the fastest old one, and the page faults were the same. The times are not given here, because they are not in a results file.
- **Same verdicts as before.** The review ran the old and the new loader on 60,000 generated files, most of them damaged: 18,421 accepted and 41,579 refused by both. `LinkChecks` compares the loader with a plain checker in every test run.
- **Broken on purpose:** 17 changes, such as skipping the last link or always using the tables. The tests caught all of them. Two of them (which checksum version is chosen) needed a test that the review asked for.
- **Search is untouched:** no change in `src/graph`, `src/distance`, `src/index_core.*` or `include/`. The callgrind gate runs in CI.

# M11b: checks

Run locally on 2026-12-27.

| Check | Where | Result |
|---|---|---|
| All C++ tests: ASan + UBSan, Release | Mac | 669 of 669 in each, before the last two tests were added; those pass on their own |
| All C++ tests, GCC Release | Linux ARM container | 673 of 673. The siftsmall recall tests skip there |
| Server and collection tests: ThreadSanitizer | Linux ARM container | 117 tests three times, and the program tests with 60 kills: no report |
| Python tests | Mac | 338 passed, 1 skipped |
| AWS setup tests, with cdk-nag | Mac | 27 of 27 |
| Image with its smoke test | ARM, GCC 14 (Debian 13) | passes |
| 10 minutes of fuzzing each, clang 18, ASan + UBSan | Linux ARM container | index files 972,588 inputs, logs 4,800,449, requests 3,261,448; no findings |

**200 kills over HTTP:** `VINDEX_CRASH_RUNS=200`, four writing clients, the server gets `SIGKILL` at a random moment.

| Build | Acknowledged writes | Lost |
|---|---|---|
| Mac, ASan + UBSan | 2,238 | **0** |
| Mac, Release | 6,998 | **0** |

The 200 kills without HTTP were repeated too: 641 (sanitizers) and 3,054 (Release) acknowledged writes, 0 lost. As before, this is about a killed process, not a power cut.

## Server benchmark on SIFT1M
`bench/results/server-sift1m-20261227-7539f1a.json`, one run on the Mac (Apple M5), M 16, ef_construction 200. Indicative, like all Mac numbers: clients and server share the machine. It was on mains power, and the library's search speed before and after differs by 0.5%.

**Searches over HTTP, k = 10** (medians of 3)

| Clients | ef | Recall@10 | Queries/s | p50 ms | p99 ms |
|---|---|---|---|---|---|
| 1 | 64 | 0.9637 | 5,966 | 0.17 | 0.21 |
| 64 | 16 | 0.8016 | 33,378 | 1.75 | 6.47 |
| 64 | 32 | 0.9033 | 31,245 | 1.86 | 6.06 |
| 64 | 64 | 0.9637 | 28,986 | 1.77 | 11.66 |
| 64 | 128 | 0.9891 | 21,341 | 0.79 | 57.23 |
| 64 | 256 | 0.9975 | 14,258 | 0.96 | 123.39 |

- **HTTP is the limit at low `ef`:** `/health`, which does nothing, reaches 37,379 requests/s with 64 clients.
- **The p99 at high `ef` is long, and the cause is not the queue for search slots.** That was the first guess, and waiting searches now get their turn in order of arrival. The run after that change, `bench/results/server-sift1m-20261227-b5f9011.json`, gives:

| ef | Queries/s before | after | p99 ms before | after |
|---|---|---|---|---|
| 64 | 28,986 | 28,582 | 11.66 | 9.58 |
| 128 | 21,341 | 21,012 | 57.23 | 41.05 |
| 256 | 14,258 | 14,041 | 123.39 | 117.71 |

  With one run each, the small differences prove nothing.
- **The cause is busy cores.** A short experiment on 100,000 vectors compared the time in the server's own log with the time the clients saw. Inside the server p99 was short; the wait came before the request was read or after it was answered. Ten searches at once use all ten cores, so the threads that read requests, and the clients on the same Mac, wait for a core. With 8 searches at once (`VINDEX_SEARCHES`) the long p99 was gone, for a few percent fewer queries per second. The figures are not given here, because they are not in a results file.
- **Whether Linux does the same is open.** Its scheduler is different, and on AWS the clients get a core of their own. The default (one search per core, ADR 0016) stays until it is measured there.

**Writes, 64 clients, into a new collection of 20,000 points**

| Mode | Points per request | Points/s | p99 ms | Requests per sync |
|---|---|---|---|---|
| durable | 1 | 7,682 | 11.99 | 52 |
| fast | 1 | 15,479 | 7.31 | 20,000 |
| durable | 100 | 16,137 | 443 | 25 |
| fast | 100 | 16,502 | 438 | 200 |

- **Waiting longer to form a group doesn't help:** 1, 2 and 5 ms give 7,224, 6,454 and 4,697 points/s. The default of 0 stays.
- **The whole dataset, durable, 100 points per request:** 5,232 points/s (191 s), including a snapshot every 100,000 points.

**Recovery after `SIGKILL`**

| Points in the log after the snapshot | Seconds until it answers |
|---|---|
| 0 | 0.33 |
| 10,000 | 2.71 |
| 50,000 | 11.79 |
| 100,000 (the default limit) | 23.08 |
