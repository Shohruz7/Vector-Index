# M6: decisions

The model itself is ADR 0003. These are the smaller choices made while building it.

- **Unlinked nodes read as "full".** `children_` holds a sentinel above the cap until the node's parent links to it, so choosing a parent needs no separate "ready" flag.
- **Everything that can throw happens before a parent slot is reserved.** Buffers for relinking are allocated up front. That is also why the fallback scan can safely wait for other inserts.
- **Plain atomics instead of `std::atomic_ref`** for list words: the same loads, without `const_cast`.
- **`NestedLinkStore` stays single-threaded** and rejects `threads > 1`. The other ablation variants use the flat store, so they work in parallel too. (The plan said all variants would reject it.)
- **Counters that inserts write are kept apart from the members searches read**, so inserts don't keep evicting them from other cores' caches.
- **Parallel recall is compared as a mean of 5 builds.** One 10K build can move by more than 0.01 on its own; see `results.md`.
- **Tests use one temp folder per process**, so `ctest -j` is safe.
