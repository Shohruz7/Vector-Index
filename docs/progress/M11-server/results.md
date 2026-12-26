# M11a: results

Checks run locally on 2026-12-26. There are no benchmark numbers yet: write speed and recovery time belong to M11b, the start-up time to the faster opening.

| Check | Where | Result |
|---|---|---|
| All C++ tests: ASan + UBSan, Release | Mac | 592 of 592 in each (AVX2 and AVX-512 cases skip on ARM) |
| All C++ tests: ThreadSanitizer | Mac | 588 of 588, no report. The four out-of-memory tests aren't built there |
| Collection, log and file tests, GCC 13 Release | Linux ARM container | 107 of 107, and the 3 out-of-memory tests of the collection |
| 10 minutes of fuzzing the log reader, clang 18, ASan + UBSan | Linux ARM container | 2,267,957 inputs, no findings |
| Python tests | Mac | 109 passed, 1 skipped |

## 200 kills
`VINDEX_CRASH_RUNS=200 vindex_tests --gtest_filter='CollectionCrash.*'`: a process with four writing threads gets `SIGKILL` at a random moment, again and again, up to 25 times per collection.

| Build | Acknowledged writes | Lost | While opening | While recovering | In a snapshot | In a compaction | Record cut short |
|---|---|---|---|---|---|---|---|
| Mac, ASan + UBSan | 498 | **0** | 42 | 62 | 10 | 94 | 18 |
| Mac, Release | 1,840 | **0** | 40 | 62 | 50 | 4 | 57 |
| Linux ARM container, GCC Release | 6,168 | **0** | 33 | 56 | 20 | 15 | 85 |

- The Mac rows were measured before the last change, which only replaced how a directory is listed. The Linux row includes it.
- "While recovering" counts extra kills, on top of the 200.
- **Say it as "killed process", not "power cut".** What a killed process wrote stays in the system's memory, so this test would pass without a single sync. The syncs are tested separately, with injected file calls.

## Breaking the rules on purpose
Nine rules of ADR 0015 were broken one at a time in a copy of the code, such as acknowledging without a sync, or keeping the log only back to the newest snapshot. The tests caught eight. The ninth, repeating a failed sync, got through until `AFailedSyncStopsWritesUntilReopened` was extended to check for it.
