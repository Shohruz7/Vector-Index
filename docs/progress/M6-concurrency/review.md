# M6: review notes

## Read closely
1. **`HnswGraph::link`, the order of steps 2 to 4** (`src/graph/hnsw.hpp`). Parent slot, own lists, parent link, opening the node, other links. Reordering them can lose nodes without a TSan report.
2. **`reserve_parent`** (same file). Why the retry loop always ends.
3. **`insert_checked`** (`src/index_core.hpp`). Which id is given back after a failure, and why.

## Reviewer findings (2026-12-23)
No data race, lost link, deadlock or reachability bug found by reading the code. Fixed:
- a failed parallel batch can leave gaps in the labels: how to finish it is now documented and tested;
- the writer gate had no test: two added, and each fails when its half of the gate is removed;
- added a property test over random data and thread counts, and an entry-point packing test;
- `add_link` is `noexcept`, and some doc comments were made exact.

Open: the recall criterion (mean of 5 builds, or each build), see `results.md`.

## Known limits
- Threads that call `add()` without a pause can keep `add_batch()` waiting (`std::shared_mutex` may prefer readers).
- An `add()` that runs out of memory while others run can lose one slot of capacity.
- Many threads inserting near-identical vectors repeat full scans for a parent (`parent_fallbacks`).

## Check on the first CI run
- The TSan job's time, now that it has the parallel recall test.
- `perf.yml` compares two commits for the first time.
- Start `nightly.yml` by hand once it is on `main`.
