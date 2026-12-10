# M2: review

## Read closely
1. **`src/graph/hnsw.hpp` → `insert`, `linked_list`, `choose_parent`.** The ADR 0012 tree and the two-phase insert. Pruning keeps the protected edges first, so `parent_[id]` has to be known while the lists are being prepared, and it is (it's passed in as `id_parent`).
2. **`select_neighbors`.** The Algorithm 4 heuristic with protected entries. Like hnswlib, it keeps every candidate when there are no more than `max`.
3. **`src/index.cpp` → `check_vector`, `insert_checked`.** The norm bound, and the rollback order.

## M2a reviewer findings (subagent) and what happened
| # | Severity | Finding | Fix |
|---|---|---|---|
| 1 | blocking | Finite ±3e38 under inner product → NaN distance → fallback returned the sentinel → out-of-bounds write | ‖v‖² ≤ FLT_MAX/4 for vectors and queries; `choose_parent` starts from a real node and throws `logic_error` if none is found; tests for all 3 metrics |
| 2 | should | "Unchanged on throw" was false for `bad_alloc` (label map and graph committed early) | two-phase insert, label rolled back; fault-injection test |
| 3 | should | `no_label` accepted as a user label | rejected, with a test |
| 4 | should | fallback test didn't check invariants, or that the fallback ran | asserts parent = i − 1 (path), invariants every insert, `parent_fallbacks() > 0`; plus a no-fallback test |
| 5 | should | property dims 1..16, the plan said 1..32 | 1..32 |
| 6 | should | progress docs stale | this folder, PROGRESS.md |
| nits | — | upper-layer vector header per node; span from a pointer; clamp comment; unknown `Metric`; m × capacity overflow; `const` search doc; 64-bit `static_assert`; siftsmall test checked only the base file | all fixed |

Tested by the reviewer and still true: strong connectivity held over 1,500 ASan cases; the `search_layer` stop rule, determinism and exhaustive equality are correct.

## M2b reviewer findings
Nothing blocking, and no equivalence bug: `search_layer` only asks whether a node was visited, and both stores keep list order.
| # | Severity | Finding | Fix |
|---|---|---|---|
| 1 | should | exception path tested for one combination only | fault injection over all 6; same fault schedule → identical graphs, retries included |
| 2 | should | `VisitedSet::resize` meant different things in each set, and the graph never calls it | concepts reduced to exactly what the graph uses; `resize` removed |
| 3 | should | bitset bounds assert allowed ids up to the next multiple of 64 | exact `capacity_` assert |
| nits | — | narrow-beam probes (ef < k is a no-op), fallback count, spare capacity, stale flat upper lists, hash-set reset cost wording, includes | fixed |
| nit | — | the 5 ablation instantiations live in the core library | **deferred to M4**: move them to a TU that only tests and `vindex-bench` link, if size or compile time matters |

## Deviations from the approved plan
- The siftsmall recall test **skips in the unoptimised ASan build** (66 s there; ctest runs serially). It runs in release and tsan, both part of `make test` and CI. The plan had considered a shared fixture or a lower efC in Debug; neither fit.
- Added beyond the plan: the norm bound, the two-phase insert, `parent_fallbacks()`, `tests/hnsw_exception_test.cpp`.
- M2b: the typed `resize` test was replaced by an exact-capacity test once `resize` was removed.

## Open questions
1. **Fallback cost at scale.** Each fallback is an O(n·d) scan. There were 0 on siftsmall; SIFT1M in M3 will show whether it stays rare. If not, a cheaper fallback (e.g. search outward from the nearest candidate's own parent) would need an ADR 0012 amendment.
2. **Recall cost of pinned slots** compared with hnswlib at equal parameters: measured in M3 at equal recall (ADR 0010).

**Answered in M3b** (`bench/results/sweep-sift1m-sift1m-full-20261210-bb0dddc.json`, details in [`../M3-comparison-harness/results.md`](../M3-comparison-harness/results.md)):
1. 0 parent fallbacks in all 9 SIFT1M builds. No amendment to ADR 0012 needed.
2. No measurable recall cost: at M16 efC200 vindex is within 0.0007 of hnswlib's recall at every ef, with no consistent sign.

## Watch in later milestones
- **M6:** `parent_` / `children_` must change under the same lock as the neighbour lists. The prepare/commit split is the natural seam for that.
- **M4 cost model:** `BitsetVisited` reset is O(capacity/64) on *every* `search_layer` call (build included); `UnorderedSetVisited` reset is O(largest bucket count so far).
- **M7:** memory per node is now the layer-0 block (4·(1+2M) B) + 4 B upper slot + 8 B tree state + 1 B level.
- **M9 (deletes):** compaction must re-parent children (ADR 0012).
