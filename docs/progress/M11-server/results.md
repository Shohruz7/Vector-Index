# M11a: results

Checks run locally on 2026-12-26. There are no benchmark numbers yet: write speed and recovery time belong to M11b, the start-up time to the faster opening.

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
- **No citable time yet.** A SIFT1M run of `bench/startup.py` on 2026-12-26 was not kept: other programs were compiling, and the build and the f32 search, whose code had not changed, were slower than in the earlier run too. It has to be repeated on a quiet machine and compared with 0.578 s to the first result (`bench/results/startup-sift1m-20261225-1ebbf82.json`).
- **Faster in a direct comparison.** The old and the new code opened the same SIFT1M files in turn, six times each: f32 and int8, `load()` and `open_mmap()`, cached and not. In all eight cases the slowest new sample beat the fastest old one, and the page faults were the same. The times are not given here, because they are not in a results file.
- **Same verdicts as before.** The review ran the old and the new loader on 60,000 generated files, most of them damaged: 18,421 accepted and 41,579 refused by both. `LinkChecks` compares the loader with a plain checker in every test run.
- **Broken on purpose:** 17 changes, such as skipping the last link or always using the tables. The tests caught all of them. Two of them (which checksum version is chosen) needed a test that the review asked for.
- **Search is untouched:** no change in `src/graph`, `src/distance`, `src/index_core.*` or `include/`. The callgrind gate runs in CI.
