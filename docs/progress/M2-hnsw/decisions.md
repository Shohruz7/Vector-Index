# M2: decisions

| Decision | Why | Alternative |
|---|---|---|
| Built the optimised layout in M2, kept the simple variants for M4 | You asked to optimise now; M4 still gets its before/after rows | the original order (simple first, optimise in M4) → ADR 0001 |
| Guaranteed reachability with a protected parent tree | the paper's heuristic (and hnswlib) can orphan nodes | protecting the last incoming link: not enough, a 2-node cycle defeats it → ADR 0012 |
| Heuristic without `extendCandidates` / `keepPrunedConnections` | matches hnswlib's defaults, so the M3 comparison is fair | the paper's optional flags |
| `(distance, id)` order everywhere | ties stay deterministic, and exhaustive search equals brute force exactly | distance only (ties depend on heap order) |
| Levels from raw `mt19937_64` bits | `uniform_real_distribution` is implementation-defined, so the same seed would give different graphs on libc++ and libstdc++ | `std::uniform_real_distribution` |
| `Index` rejects NaN, ±inf and vectors with ‖v‖² > FLT_MAX/4 | NaN breaks the heap ordering; finite huge values overflowed IP to NaN and crashed the parent fallback (review finding). The bound keeps every distance finite by Cauchy–Schwarz | document a precondition |
| `add_batch` validates every row before inserting | the index is unchanged when it throws | insert until the first bad row |
| Batch search pads with `no_label` and +inf | `Matrix` can't have 0 columns; this matches FAISS's −1 padding | return a ragged structure |
| A node's own list may hold M + 1 (≤ M0) entries | its parent is added when the heuristic didn't keep it (a detail of ADR 0012, recorded here) | evict a heuristic pick |
| Two-phase insert (prepare into locals, noexcept commit) | strong exception guarantee, including `bad_alloc`; it's also the shape M6 needs (compute outside locks, commit under them) | document "discard the index after bad_alloc" |
| `no_label` (UINT64_MAX) is reserved | it's the padding value in batch results | let users pick it and get ambiguous results |
| siftsmall HNSW recall test runs only in optimised builds | it takes 66 s under ASan and ctest runs serially; the property tests cover the graph code under ASan | lower efC in Debug only (tests a different config) |
| Search is `const` but uses per-index scratch | single-threaded in M2; the header says so; M6 makes it per thread | non-`const` search |
| (M2b) Policies as C++20 concepts | a wrong policy fails to compile with a readable error; the interface is written down in one place | unconstrained templates |
| (M2b) All 6 combinations instantiated in the library | M4's `vindex-bench` can pick any variant without compiling the graph headers again | instantiate only in tests |
| (M2b) Equivalence = identical graph, not just identical results | stronger, and it localises a failure to the node and layer | compare search output only |
