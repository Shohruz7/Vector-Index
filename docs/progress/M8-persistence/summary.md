# M8a: what was built (file format, save, load)

Branch `task/M8-persistence` · task file `docs/tasks/M8.md` · plan `docs/tasks/M8a-plan.md` · ADR 0007 · status: **done locally, not pushed**. M8b (mapped open, Python, measurements) is next.

## The pieces
| Piece | Where | What it does |
|---|---|---|
| CRC-32C | `src/persist/crc32c.*` | Software checksum; M11's WAL will reuse it |
| Format | `src/persist/format.*` | Header, section table and layout, with checked arithmetic |
| Files | `src/persist/posix_file.*` | `AtomicFile` (write, sync, rename, sync directory) and read-only mappings |
| Index file | `src/persist/index_file.*` | Writes an index; opens one and checks its CRCs and structure |
| API | `include/vindex/index.hpp` | `Index::save(path)`, `Index::load(path)` |
| Fuzzing | `fuzz/`, preset `fuzz` | Loads, searches and adds to mutated files; 1 minute per PR, 10 minutes nightly |

## Acceptance criteria
| Criterion (`docs/tasks/M8.md`) | How it is met |
|---|---|
| ADR 0007 accepted, SPEC §6.7 first | commit 9eff34b |
| Same results, size, params and stats | `SaveLoad.AReloadedIndexIsTheSame`, `SaveLoadProperty`, `RecallHnswSiftsmall` |
| Half build + load + rest = whole build | `SaveLoadF32.BuildingOnGivesTheSameGraphAsNeverStopping` |
| Id gap, empty, single vector | the gap test and `SaveLoadF32` in `tests/save_load_test.cpp` |
| Version 1 fixture on x86 and ARM **in CI** | `SavedFile.Version1Fixture*` passes on Mac, Linux ARM and emulated x86; **waits for CI** |
| Any flipped byte or cut | `SavedFile.EveryFlippedByteIsDetected`, `EveryTruncationIsDetected` |
| Bad structure with correct CRCs | `BadStructure.IsRejected` |
| Newer version, unknown section | `IndexFormatErrors` |
| Failed save steps | `AtomicFile.*`, `SaveLoadErrors.AFailingSystemCallKeepsTheOldFile` |
| 100 kills | `SaveCrash.AKillLeavesTheOldOrTheNewFile` |
| Searches during a save, TSan | `SaveConcurrency.*`, TSan suite |
| Fuzz target gets past the CRCs, 10 clean minutes | [results.md](results.md) |
| `make lint` and `make test` in CI | pass locally, run as separate parts; **waits for CI** |
