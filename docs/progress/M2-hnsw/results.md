# M2: results

These numbers come from **test output**, not from `bench/results/`: `vindex-bench` gets an HNSW mode in M3. They are correctness measurements, not resume claims. QPS isn't measured in M2.

## Recall on siftsmall
Config: M = 16, efC = 200, seed = 100, k = 10, the 100 provided queries, ground truth from `siftsmall_groundtruth.ivecs`.
Source: `RecallHnswSiftsmall.RecallAt10AtLeast095`, which prints the curve. Reproduce with:
`cmake --build --preset release && build/release/vindex_tests --gtest_filter='RecallHnswSiftsmall.*'`

| ef | 10 | 12 | 16 | 20 | 24 | 32 | 48 | 64 | 128 |
|---|---|---|---|---|---|---|---|---|---|
| recall@10 | 0.935 | 0.954 | **0.969** | 0.979 | 0.987 | 0.993 | 0.995 | 0.996 | 0.999 |

- The graph is deterministic, so the Debug+ASan and Release builds give **identical** curves.
- The test asserts ≥ 0.95 at ef = 16.
- Parent fallbacks (ADR 0012 full scans) on this build: **0** of 10,000 inserts.
- The curve didn't change after the two-phase insert refactor: same graph, same recall.
- Build time (single thread, Apple M5, 2026-12-09): 1.00–1.01 s in Release (`-O3`, scalar kernels), 66.26 s in Debug+ASan. The M3 harness will measure this properly; this is not a comparison with hnswlib.

## Reachability mutation check
These experiments show the property tests catch the failure ADR 0012 prevents. Both used temporary edits that were then reverted:
- **Protection off:** the property failed after 7 cases, shrunk to "after inserting node 5: node 1: missing tree link to parent 0".
- **Protection off and the tree checks off (connectivity only):** failed after 18 cases, shrunk to "after inserting node 5: layer 0 not strongly connected: 5 of 6 reachable from the entry point". So without the tree, plain HNSW pruning really does disconnect layer 0, even on a 6-node graph.

## Variant equivalence mutation check (M2b)
A planted bug (the bitset sets bit `id % 32` but reads bit `id % 64`; temporary edit, reverted) failed both equivalence tests. The property shrank it to "Flat+Bitset: search k=1 ef=35 differs", and the 2,000-node build reported differing neighbour lists.
