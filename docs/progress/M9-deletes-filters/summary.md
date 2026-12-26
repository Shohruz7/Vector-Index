# M9a: what was built (remove, compaction, file version 2)

Branch `task/M9-deletes-filters` · task `docs/tasks/M9.md` · plan `docs/tasks/M9a-plan.md` · ADR 0005 · status: **done on the branch**, not pushed. M9b (tags and filters) is next.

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
| Stress test with removes, TSan | `make test-tsan` passes; see results. **The nightly CI run is still open** |
| Plain search unchanged | siftsmall graph digest and recall unchanged; callgrind in [results](results.md) |
| Recall after 50% removed and compacted | [results](results.md): identical to a fresh build |
| Python | `test_remove`, `test_compacted`, `test_compacted_and_remove_release_the_gil` |
| `make lint` and `make test` **in CI** | **open**: pass on the Mac; CI runs after the push |
