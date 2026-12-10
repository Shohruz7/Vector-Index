# M2: what was built (M2a + M2b)

Branch `task/M2-hnsw` · task file `docs/tasks/M2.md` · ADRs 0001, 0012 (accepted), 0011 · status: **done** (M2a: index + reachability; M2b: ablation variants)

## Library
| Piece | Where | Notes |
|---|---|---|
| Level generator | `src/graph/level.hpp` | `floor(−ln U · mL)`; U from raw `mt19937_64` bits, so a seed gives the same levels on libc++ and libstdc++ |
| Visited set | `src/graph/visited.hpp` | generation-stamped `uint32` array; O(1) reset; cleared only on epoch wrap (ADR 0001) |
| Link store | `src/graph/link_store.hpp` | layer 0: one flat array of `[count][M0 ids]` blocks; upper-layer lists only for level ≥ 1 nodes (ADR 0001) |
| HNSW graph | `src/graph/hnsw.hpp`, `hnsw.cpp` | `HnswGraph<Links, Visited>`: greedy descent, SEARCH-LAYER, Algorithm 4 heuristic, search; ADR 0012 parent tree; **two-phase insert** (prepare, then noexcept commit: a throw leaves the graph unchanged); parent-fallback counter |
| Public API | `include/vindex/index.hpp`, `src/index.cpp` | pimpl `Index`: `add`, `add_batch`, single and batch `search`, labels ↔ ids; rejects NaN/inf and vectors with ‖v‖² > FLT_MAX/4 (distances can't overflow) |
| Test access | `src/index_internal.hpp` | read-only graph and vectors, for invariant tests |
| Policy concepts (M2b) | `src/graph/policies.hpp` | C++20 `LinkStore` and `VisitedSet`; `HnswGraph` is constrained by them |
| Ablation variants (M2b) | `link_store.hpp`, `visited.hpp` | `NestedLinkStore` (vector per node per level), `BitsetVisited`, `UnorderedSetVisited`; all 6 combinations compiled in `hnsw.cpp`; `Index` uses the default |

## How reachability is guaranteed (ADR 0012)
- Every layer-0 node except the first gets a **parent**: the closest search candidate with fewer than `M0/2` children. If every candidate is at the cap, a full scan picks the nearest node below it, and one always exists.
- The two links between a node and its parent are **never pruned**: they are kept first, and the heuristic fills the remaining slots.
- These links form a bidirectional spanning tree, so layer 0 is **strongly connected after every insert**.

## Tests (130 C++ tests; ASan+UBSan, Release, TSan)
- `graph_parts_test`: level distribution (P(level ≥ 1) = 1/M, mean = 1/(M−1)), seed determinism; **typed tests over every visited set** (reset, 64-bit word boundaries, exact capacity) **and both link stores** (isolation, upper layers, re-adding a node after a failed insert); the epoch wrap.
- `hnsw_unit_test`:
  - the heuristic on 2-D points (shadowing, max, protected entries);
  - parent choice; the fallback with cap = 1 (asserts the path-shaped tree, the invariants after every insert, and a fallback count > 0);
  - exhaustive search equals brute force.
- `index_test`:
  - every `InvalidArgument` path (params incl. unknown metric and size overflow, dims, NaN/inf, overflow-prone norms, duplicate or reserved label, full index, k = 0);
  - `add_batch` is atomic;
  - padding, labels, cosine scale invariance;
  - all 3 metrics equal brute force.
- `hnsw_property_test` (RapidCheck):
  - **invariants after every insert**, including strong connectivity;
  - exhaustive search equals the oracle exactly;
  - same seed, same graph.
- `hnsw_exception_test`: faults injected mid-insert through a throwing Visited wrapper, for **all 6 combinations**. After each fault the graph is unchanged and valid, and the same fault schedule builds identical graphs in every variant.
- `hnsw_variants_test` (M2b): every combination builds the identical graph (levels, tree, lists in order) and returns bit-identical searches at ef = 1, k, 2k, n (RapidCheck), plus a 2,000-node build at ef = 10 and 50.
- `recall_hnsw_siftsmall_test`: recall@10 ≥ 0.95 at ef = 16, plus invariants on the 10K graph (release and tsan builds).

## Acceptance criteria
| Criterion | Status | Evidence |
|---|---|---|
| recall@10 ≥ 0.95 on siftsmall at a stated ef, as a CI test | ✅ | 0.969 at ef = 16 (`RecallHnswSiftsmall`, see [results](results.md)) |
| No self-links, degree ≤ max, links only to existing nodes and levels | ✅ | `HnswProperty.InvariantsHoldAfterEveryInsert` |
| Layer 0 strongly connected after every insert | ✅ | same property, forward and backward BFS; also checked on the 10K graph |
| Spanning tree valid (parent links both ways, children ≤ cap) | ✅ | same property |
| ef ≥ size gives exactly brute force | ✅ | `HnswProperty.ExhaustiveSearchEqualsBruteForce`, `Index.MatchesBruteForceForEveryMetricWhenExhaustive` |
| Same seed builds the same graph | ✅ | `HnswProperty.SameSeedBuildsSameGraph` |
| Parent fallback exercised | ✅ | `HnswGraph.ParentFallbackWhenCandidatesAreFull`; property tests vary the cap from 1 to M0−1 |
| Bad input throws a clear error | ✅ | `Index.*` failure-path tests |
| Index unchanged when an insert throws | ✅ | `HnswExceptionSafety.*`, `Index.AddRejects…`, `Index.AddBatch…IsAtomic` |
| `make lint`, `make test`, `make test-tsan` | ✅ | local (Apple M5); CI runs on the PR |
| Variant equivalence (every link store × visited set) | ✅ | `HnswVariants.*`; a planted bitset bug fails it ([results](results.md)) |
