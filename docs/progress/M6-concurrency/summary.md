# M6: what was built (parallel build, search during insert)

Branch `task/M6-concurrency` · task file `docs/tasks/M6.md` · ADRs 0003 (new), 0001 and 0012 (Amendment 1 each) · status: **in review; SIFT1M speedup curve not run**

## The pieces
| Piece | Where | What it does |
|---|---|---|
| Scratch pool | `src/scratch_pool.hpp` | Lends each search its visited array and cosine query buffer |
| Atomic lists | `src/graph/link_store.hpp` | Neighbour lists that can be read while they are rewritten; upper layers in fixed blocks |
| Insert order | `HnswGraph::link` in `src/graph/hnsw.hpp` | Search, reserve a parent, complete the node, then publish it through its parent first |
| Parallel build | `IndexCore` in `src/index_core.hpp` | `add_batch(vectors, threads)`, concurrent `add`, admission lock and writer gate |
| Tests | `tests/concurrency_test.cpp`, `tests/recall_hnsw_siftsmall_test.cpp` | Invariants, races, failures, stress test, pinned single-thread graph, parallel recall |
| Nightly | `.github/workflows/nightly.yml` | The stress test for 10 minutes under TSan |
| Bench flag | `vindex-bench --build-threads N` | Recorded as `config.build_threads` |
