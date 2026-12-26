# M9a: what was built (remove, compaction, file version 2)

Branch `task/M9-deletes-filters` · task `docs/tasks/M9.md` · plan `docs/tasks/M9a-plan.md` · ADR 0005 · status: **done**, PR #23. M9b is [below](#m9b-tags-filters-and-the-planner).

## The pieces
| Piece | Where | What it does |
|---|---|---|
| Accept policy | `src/graph/policies.hpp`, `search_layer` in `src/graph/hnsw.hpp` | A search can walk through nodes it may not return. M9b's filters will use it too |
| `Index::remove`, `removed()` | `src/index_core.hpp` | One atomic bit per id; the graph doesn't change |
| `Index::compacted` | `src/index_core.hpp`, `src/index.cpp` | Builds a new index from the live vectors |
| File version 2 | `src/persist/format.*`, `index_file.*` | Adds a tombstone section; version 1 files still load |
| Quantizer | `src/quant/scalar_quantizer.*` | Learns its scale from live vectors only |
| Python | `python/src/bindings.cpp` | `remove(ids)`, `compacted(threads)`, `removed` |

## Acceptance criteria
| Criterion (`docs/tasks/M9.md`) | How it is met |
|---|---|
| ADRs and SPEC before code | commit a7c8d6f |
| Removed vectors never returned, all modes | `RemoveModes.*` (f32, loaded, mapped, int8, int8 mapped; three metrics) |
| Exact with `ef >= size()`; 0, 1 or all removed | `RemoveModes`, `Remove.EverythingAndThenAddAgain`, the model test |
| Any sequence matches a model | `RemoveProperty.AnySequenceMatchesTheModel` |
| Unknown and re-used labels | `Remove.UnknownLabelsChangeNothing`, `Remove.ALabelCanBeUsedAgainForAnotherVector` |
| `add_batch` after removals | `Remove.BatchLabelsStillContinueAfterTheLastOne` |
| `compacted(1)` equals a fresh build | `Compacted.IsTheIndexBuiltFromTheLiveVectorsAlone`; siftsmall graph digests |
| Searches during compaction | `ConcurrentRemove.SavesAndCompactionsBesideRemovesAndSearches` |
| Tombstones survive save, load, mmap, quantize | `RemoveModes`, `SavedFile.Version2Fixture*`; version 1 fixtures still load |
| Damaged tombstones rejected | `BadStructure.*Tombstone*`, `*RepeatedLabelOfTwoLive*`, `SaveLoadF32.AnUnusedId*` |
| Stress test with removes, TSan | `make test-tsan` and the 10-minute nightly run on the branch pass; see [results](results.md) |
| Plain search unchanged | siftsmall graph digest and recall unchanged; callgrind in [results](results.md) |
| Recall after 50% removed and compacted | [results](results.md): identical to a fresh build |
| Python | `test_remove`, `test_compacted`, `test_compacted_and_remove_release_the_gil` |
| `make lint` and `make test` in CI | PR #23: all checks pass at f7c9e3b |

# M9b: tags, filters and the planner

Branch `task/M9b-filters`, on top of M9a · plan `docs/tasks/M9b-plan.md` · ADR 0006 · status: **done on the branch**; CI is open until the push.

## The pieces
| Piece | Where | What it does |
|---|---|---|
| Tags and filters | `include/vindex/filter.hpp` | `Tag`, `Condition`, `Filter` |
| `Index::add` and `add_batch` with tags, `search_filtered` | `src/index_core.hpp` | Tags are stored before the vector is linked, and taken back if linking fails |
| Tag index | `src/filter/tag_index.*` | Ids per tag, as a list or a bitmap |
| Planner | `src/filter/planner.hpp`, `filtered_impl()` in `src/index_core.hpp` | Scan, or walk the graph on a budget and then scan |
| File version 2 | `src/persist/*` | The tags section, with every length and id checked |
| Python | `python/src/bindings.cpp` | `add(..., tags=[...])`, `search(..., filter={...})` |

## Acceptance criteria
| Criterion (`docs/tasks/M9.md`) | How it is met |
|---|---|
| Only live matches, all modes; exact scan and exhaustive traversal; 0, 1, few or all matching; complete results | `FilterModes.*` (three metrics, seven modes), `FilteredSearch.FallsBackToAScan*` |
| Storing tags fails | `TaggedAdd.ChangesNothingWhicheverAllocationFails`: every allocation in turn, and the saved bytes don't change |
| Tagged writes beside filtered searches | `ConcurrencyStress.SearchesDuringInserts` under TSan, `ConcurrentRemove.AFilteredSearch*` |
| Tags survive everything | `FilterModes`, `SavedFile.Version2Fixture*`, `TaggedBatch.*`; **the fixtures on x86 are open until CI** |
| Loader checks | `BadTagsFile.*`, `SavedFile.EveryFlippedByte*` and `EveryTruncation*`; fuzzing in [results](results.md) |
| Planner's work, and region tags | `RecallHnswSiftsmall.FilteredSearches*`; [results](results.md) |
| Python | `test_filtered_search_*`, `test_filters_give_the_same_results_as_in_cpp`, `test_bad_tags_*`, `test_bad_filters_*` |
| Plain search unchanged | callgrind in [results](results.md) |
| `make lint` and `make test` **in CI** | **open** until the push |
