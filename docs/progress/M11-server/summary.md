# M11a: what was built (durable collections)

Branch `task/M11-server` · task `docs/tasks/M11.md` · plan `docs/tasks/M11a-plan.md` · ADR 0015 · status: **done on the branch**, except the SIFT1M start-up run. Faster opening of a saved index replaces the mapped links (ADR 0007, amendment 2).

## The pieces
| Piece | Where | What it does |
|---|---|---|
| File calls | `src/persist/posix_file.*` | `AppendFile` (append, cut back, sync) and `FileLock` |
| Log format | `server/wal_format.*` | Encodes and decodes segments; decides what is a torn write and what is damage. Memory only |
| Log files | `server/wal.*` | File names, new segments, appending, undoing a failed append |
| `Collection` | `server/collection.*` | One writing thread: group commit, applying, snapshots, compaction. Also creating and recovery |
| Faster opening | `src/persist/index_file.cpp`, `crc32c*` | Link checks without copying or sorting; CRC-32C with SSE4.2 or the ARM instructions, chosen at run time |
| Errors | `server/errors.hpp` | `CollectionFull`, `Unavailable`, `WritesStopped` |
| Crash harness | `tests/collection_crash_test.cpp`, `crash_writer.cpp`, `crash_workload.hpp` | Kills a writing process and checks what is left |
| Fuzz target | `fuzz/read_wal.cpp`, seeds in `fuzz/wal_seeds/` | One minute on every PR, ten at night |

## Acceptance criteria
| Criterion (`docs/tasks/M11.md`, M11a) | How it is met |
|---|---|
| ADR 0015 and SPEC before code | commit 9d546e8 |
| No acknowledgement before the sync, also for a shared one | `CollectionTest.DurableAcknowledgesOnlyAfterTheSync` |
| 200 `SIGKILL` runs lose nothing | `CollectionCrash.NoAcknowledgedWriteIsLost`; [results](results.md) |
| The harness can fail | `CollectionCrash.DetectsWritesAcknowledgedTooEarly` |
| A batch is there completely or not at all | the crash test compares each writer's points with the state before or after the whole request |
| Any sequence matches a model | `CollectionModel.MatchesAMap`, eight seeds, with damaged snapshots |
| Cut at every byte; damage in the middle refuses and names file and offset | `WalFormat.EveryCut*` and `EveryFlippedBit*`, `CollectionTest.ATornWriteAtAnyByte*` and `AMissingOrDamagedSegmentRefuses` |
| Damaged newest snapshot | `CollectionTest.FallsBackToTheOlderSnapshot` |
| Replay needs more slots than the capacity | `CollectionTest.CompactsWhenAWriteNeedsTheSlots` |
| Full disk | `WalWriter.AFullDiskLeavesNoPartialRecordAtAnyByte`, `CollectionTest.AFullDisk*` |
| Failed sync stops writes until reopened | `CollectionTest.AFailedSyncStopsWritesUntilReopened` |
| Clean under ThreadSanitizer | [results](results.md) |
| 10 minutes of fuzzing the log reader | [results](results.md) |
| Links: the same files are refused | `BadStructure.*`, `LinkChecks.AgreeWithAPlainCheckerOnRandomDamage` |
| Every CRC version gives the same result | `Crc32cKernels.*` |
| 10 minutes of fuzzing the index file | [results](results.md) |
| SIFT1M start-up run | **open**: needs a quiet machine and a `sudo` password |
| Callgrind gate | **open** until the push; the search code is unchanged |
| `make lint` and `make test` **in CI** | **open** until the push |
