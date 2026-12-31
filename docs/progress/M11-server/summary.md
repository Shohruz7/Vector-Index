# M11a: what was built (durable collections)

Branch `task/M11-server` · task `docs/tasks/M11.md` · plan `docs/tasks/M11a-plan.md` · ADR 0015 · status: **merged** (2026-12-26, PR #25). Faster opening of a saved index replaces the mapped links (ADR 0007, amendment 2).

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
| SIFT1M start-up run | 0.578 s before, 0.408 s after; [results](results.md) |
| Callgrind gate | passes in CI (PR #25); the search code is unchanged |
| `make lint` and `make test` in CI | pass (PR #25) |

# M11b: what was built (HTTP server)

Plan `docs/tasks/M11b-plan.md` · ADRs 0016 and 0017 · status: **merged (PR #26) and checked on AWS** (2026-12-30).

## The pieces
| Piece | Where | What it does |
|---|---|---|
| Requests and answers | `server/api.*` | JSON parsing, limits, names, the error table |
| Settings | `server/settings.*` | `VINDEX_*` variables and the two tokens |
| Collections | `server/collections.*` | All collections of a data directory, and the memory limit |
| Service, HTTP | `server/service.*`, `http_server.*`, `main.cpp` | Endpoints, cpp-httplib, signals, the `restore` command |
| Metrics, logs | `server/metrics.*` | Prometheus text and JSON lines |
| Copies in S3 | `server/uploader.*`, `src/persist/process.*` | Uploads each snapshot with the `aws` command, with retries |
| Image | `Dockerfile`, `scripts/smoke_image.sh`, `release.yml` | x86-64 and ARM, not root |
| Benchmark | `bench/server.py` | Writes, searches with 64 clients, recovery |
| AWS | `infra/lib/server-stack.ts`, `infra/scripts/check*` | One small machine without inbound ports, and its checks |

## Acceptance criteria
| Criterion (`docs/tasks/M11.md`, M11b) | How it is met |
|---|---|
| Every endpoint and error status over a socket | `HttpServerTest.EveryEndpointWorks`, `ErrorsHaveTheirStatusAndCode`, `DuringACompaction*`, `StorageErrors*`; `ServerProcessTest.ADamagedCollection*`. 500 `internal` has no request that causes it, so `UnexpectedErrorsGoToTheLogOnly` calls the handler |
| Tokens | `HttpServerTest.TokensAreCheckedFirst`, `Tokens.*` |
| Names | `ApiNames.*`, `HttpServerTest.ErrorsHaveTheirStatusAndCode` |
| Limits, memory before allocation | `ApiPoints.LimitsTheBatch`, `ApiSearch.LimitsKAndEf`, `CollectionsTest.LimitsMemoryBeforeAnythingIsCreated` |
| Bad JSON and values | `ApiBody.*`, `ApiPoints.*`, `ApiSearch.*`; ten minutes of fuzzing |
| Filters match the library | `HttpServerTest.FilteredSearchesMatchTheLibrary` |
| Searches during a compaction | `HttpServerTest.DuringACompactionOnlyWritesAreRefused` |
| Metrics | `HttpServerTest.MetricsCountWhatHappened`; `bench/server.py` reads them with Prometheus' own parser |
| `SIGTERM` | `ServerProcessTest.FinishesARunningRequestBeforeItStops`, `StopsCleanlyAndKeepsItsData` |
| 200 kills over HTTP | `ServerProcessTest.AKillLosesNoAcknowledgedWrite`; [results](results.md). The nightly job is set up and starts after the merge |
| Tokens not in logs | `HttpServerTest.TokensAndBodiesAreNotLogged`, `Settings.NeverQuotesAToken` |
| Uploads, restore | `UploaderTest.*`, `ServerProcessTest.Uploads*` |
| Image | the ARM image is built and passes the smoke test on the Mac; both architectures passed in the `release` workflow |
| Local benchmark | [results](results.md) |
| AWS | server benchmark on c7i and c7g, and a deployed server with S3 restore; [results](results.md), [log](aws.md) |
