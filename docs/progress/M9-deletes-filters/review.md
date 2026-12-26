# M9a: review notes

## Read closely
1. `remove()` and `search_impl()` in `src/index_core.hpp`: why a node that isn't linked can't be removed, and why results are checked a second time.
2. `search_layer` in `src/graph/hnsw.hpp`: rejected nodes are expanded but don't count towards `ef`. That is what keeps results complete.
3. `copy_live_to()` in `src/index_core.hpp`, and the comment on `Index::compacted`: writes made before the caller swaps the indexes go to the old one.

## Known limits
- Removed vectors use capacity until compaction, so replacing vectors fills the index.
- Compaction needs memory for two indexes and the time of a full build.
- After compaction, automatic labels can collide with labels in use. `add_batch` then adds nothing; Python's `add` keeps the rows before the collision.
- `remove()` relies on `link()` not being able to fail once it has opened the node. A new step there that can throw would break this.
- Only random removals were measured, not a whole region.

## Later
- The §12.5 filter benchmark on SIFT1M, with the crossover plot.
- M11: when to compact (SPEC suggests 20%), and holding or replaying writes during the swap.
