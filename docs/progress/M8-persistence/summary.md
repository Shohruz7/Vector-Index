# M8a: what was built (file format, save, load)

Branch `task/M8-persistence` · task file `docs/tasks/M8.md` · plan `docs/tasks/M8a-plan.md` · ADR 0007 · status: **merged** (PR #21). M8b (mapped open, Python, measurements) is next.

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
| Version 1 fixture on x86 and ARM **in CI** | `SavedFile.Version1Fixture*` passes in all four `test` jobs on PR #21 |
| Any flipped byte or cut | `SavedFile.EveryFlippedByteIsDetected`, `EveryTruncationIsDetected` |
| Bad structure with correct CRCs | `BadStructure.IsRejected` |
| Newer version, unknown section | `IndexFormatErrors` |
| Failed save steps | `AtomicFile.*`, `SaveLoadErrors.AFailingSystemCallKeepsTheOldFile` |
| 100 kills | `SaveCrash.AKillLeavesTheOldOrTheNewFile` |
| Searches during a save, TSan | `SaveConcurrency.*`, TSan suite |
| Fuzz target gets past the CRCs, 10 clean minutes | [results.md](results.md) |
| `make lint` and `make test` in CI | pass on PR #21 |

# M8b: mapped open, Python, start-up measurements

Branch `task/M8b-mapped-open` · plan `docs/tasks/M8b-plan.md` · status: **done**, PR #22, CI green on dfead6e.

## The pieces
| Piece | Where | What it does |
|---|---|---|
| `Index::open_mmap(path)` | `src/index.cpp`, `src/index_core.hpp` | Leaves the f32 rows in the file, unchecked; checks and copies everything else. Read-only |
| Row sources | `src/graph/policies.hpp`, `src/persist/mapped_rows.hpp` | The search takes any source of rows; mapped rows are a small view |
| Python | `python/src/bindings.cpp` | `Index.save(path)`, `Index.load(path, mmap=False)`, `IoError`, `FormatError` |
| Start-up timing | `vindex-bench --save-index / --open-index`, `bench/startup.py` | One process per sample: open, first result, first 1,000 queries, page faults |

## Acceptance criteria
| Criterion (`docs/tasks/M8.md`) | How it is met |
|---|---|
| Same results as `load()` | `SaveLoad.AMappedIndexIsTheSame`, `RecallHnswSiftsmall` |
| No f32 bytes on the heap, read-only | `SaveLoad.AMappedIndexIsTheSame`, `AMappedIndexIsReadOnly` |
| Damage outside the f32 rows throws; NaNs are harmless | `SavedFile.AMappedOpenDetectsEveryFlippedByteOutsideTheRows`, `SaveLoad.DamagedRowsInAMappedIndexAreHarmless`, `UndamagedRowsOfAMappedIndexKeepTheirDistances` |
| Survives its file being replaced | `SaveLoad.AMappedIndexSurvivesItsFileBeingReplaced`, `AnIndexOpenedFromALeftoverTmpCanBeSaved` |
| Callgrind within 5%, same siftsmall ids | [results.md](results.md), `RecallHnswSiftsmall` |
| Python round trip and errors | `python/tests/test_index.py` |
| SIFT1M run | [results.md](results.md) |
| `make lint` and `make test` in CI | pass on PR #22 |
