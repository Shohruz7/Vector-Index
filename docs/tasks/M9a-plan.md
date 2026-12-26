# M9a implementation plan: remove and compact

Status: go-ahead 2026-12-25. Task: [M9](M9.md), M9a part. ADR 0005. Branch: `task/M9-deletes-filters`.

## Interfaces
```cpp
// include/vindex/index.hpp
bool remove(std::uint64_t label);                                    // InvalidArgument if read-only
[[nodiscard]] Index compacted(std::size_t threads = 1) const;        // InvalidArgument if read-only
[[nodiscard]] std::size_t removed() const noexcept;

// src/graph/policies.hpp        which nodes may be results; the traversal still expands the others
template <class A> concept AcceptPolicy = ...;   // bool operator()(uint32_t) noexcept
struct AcceptAll;                                // compiles to nothing

// src/graph/hnsw.hpp            one more argument on the search that takes Stats
search(q, k, ef, vectors, stats, accept = AcceptAll{});

// src/persist/format.hpp
Header::version (1 or 2), SectionId::tombstones = 8
```
Python: `Index.remove(ids) -> int` (how many were in the index), `Index.compacted(threads=1)`, `Index.removed`.

## Steps
Each ends with a passing test run and a commit.
1. **Accept policy** in `search_layer`. Tests: a hand-made graph where the only path leads through a rejected node; everything rejected; rejecting nothing gives the same results and counters.
2. **`remove()`** in `IndexCore`: tombstone bits, `size()` against `removed()`, automatic labels, the check before results are returned. Tests: every search mode, re-adding, all removed, read-only indexes, `add_batch` afterwards.
3. **`compacted()`**, sharing `add_batch`'s worker loop. Test: the same graph as a fresh build, for all metrics.
4. **File version 2.** Tests: round trips in every mode, damaged tombstones, version 1 fixtures, new version 2 fixtures (also fuzz seeds). The fuzz target removes too.
5. **Model test:** random add, remove, re-add, save + load and compact against a list and brute force, with the graph invariants after each step.
6. **Concurrency:** removes in the nightly stress test; remove against save and compact. TSan.
7. **siftsmall:** recall and work per query, before and after compaction, and with new vectors on top of removed ones.
8. **Python.**
9. **Checks:** lint, all test suites, callgrind against `origin/main` in a Linux container, a review of the diff, the docs.

## Points that are easy to get wrong
- "Is the graph empty?" must ask the graph, not `size()`: with every vector removed, the next insert is not the first node.
- `remove()` can run before the graph has counted the same insert, so `size()` must not go below zero.
- A removed id keeps its label in memory and in the file; only live labels are unique.
- Rows for `compacted()` are already normalised (cosine). Normalising again would change bits, and so the graph.
