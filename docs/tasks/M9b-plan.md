# M9b implementation plan: tags and filtered search

Status: **approved 2026-12-26,** with tags in `add_batch()` added. Task: [M9](M9.md), M9b part. ADR 0006. Branch: `task/M9b-filters`, on top of M9a (PR #23). **Implemented.**

## Interfaces
```cpp
// include/vindex/filter.hpp
using TagValue = std::variant<std::uint64_t, std::string>;      // 1 and "1" are different values
struct Tag { std::string key; TagValue value; };                // a key may appear more than once
struct Condition { std::string key; std::vector<TagValue> any_of; };
using Filter = std::vector<Condition>;                          // all must hold; {} matches everything

// include/vindex/index.hpp
void add(std::span<const float> vector, std::uint64_t label, std::span<const Tag> tags);
void add_batch(const Matrix<float>& vectors, std::span<const std::vector<Tag>> tags, std::size_t threads = 1);
std::vector<Neighbor> search_filtered(query, k, ef, const Filter&, rerank_k = 0) const;
SearchWithStats search_filtered_with_stats(query, k, ef, const Filter&, rerank_k = 0) const;

// src/filter/tag_index.hpp       internal; the caller locks
class TagIndex;                   // add (all or nothing), undo (can't fail), matching(filter) -> bitmap
// src/filter/planner.hpp
bool scan_first(std::size_t matches, std::size_t ef, std::size_t n);   // m^2 <= 12 * ef * n
```
Python: `add(vectors, ids=None, tags=None)` with one dict per row, and `search(..., filter=None)` with one dict. A dict value is an int, a string, or a list of them: `{"lang": "en", "year": [2025, 2026]}`.

## Files
- **New:** `include/vindex/filter.hpp`, `src/filter/{tag_index.hpp,tag_index.cpp,planner.hpp}`, `tests/{tag_index_test,filter_test}.cpp`.
- **Changed:** `src/index_core.hpp`, `src/index.cpp`, `src/graph/{policies,hnsw}.hpp` (the budget), `src/persist/{format,index_file}.*`, `python/src/bindings.cpp`, `fuzz/load_index.cpp`, version 2 fixtures, ADRs 0003, 0006 and 0007, CMake and the existing tests.

## Steps
Each ends with a passing test run and a commit.
1. **`TagIndex`:** lists that turn into bitmaps, AND of ORs, undo. Tests: against a simple model with random tags on both sides of the switch point; every allocation failing in turn; unknown keys and values; empty conditions.
2. **Tagged `add()`** in `IndexCore`, with the lock. Tests: a failure at every allocation leaves the index and the tags unchanged, also for the first vector.
3. **Scan and traversal,** each forced by tests through `IndexCore`. Tests: both against brute force over the matches, in all four modes; 0, 1, fewer than `k` and all matching; removed vectors.
4. **Budget and planner.** The budget is part of the filter's accept policy, so plain search compiles to the same code. Tests: the choice for given counts; the fallback; stats that add up both parts; complete results when the matches are far away.
5. **`compacted()` and `quantize()`** keep tags.
6. **Tags in file version 2** (below), new version 2 fixtures and fuzz seeds; the fuzz target searches with a filter. This freezes version 2.
7. **Concurrency (TSan):** tagged adds and removes beside filtered searches, also in the nightly stress test.
8. **siftsmall:** the two recall and distance criteria in M9.md.
9. **Python.**
10. **Checks:** lint, all suites, callgrind, 10 minutes of fuzzing, a review of the diff, the docs.

## Tags in the file
One more section, id 9, always present in version 2: the number of tags, then for each tag its key, kind, value, and its ids in ascending order.

The loader checks that every length fits in the section before it allocates, tags are in strict order (so none appears twice), ids are strictly ascending, in use and not gaps, no tag is without ids, and nothing is left over. A bitmap is only built for a tag with more than `capacity / 32` ids, so a small file can't ask for a lot of memory through its tags.

## One correction to ADR 0006
It says the tag lock is never held together with another lock. That can't hold for the **first** vector, which is linked while the admission lock is held. New rule: writer gate, then admission, then tags. Nothing takes the admission lock while it holds the tag lock, so there is still no deadlock.

## Points that are easy to get wrong
- When an insert fails, its tags must be taken out **before** its id is given back, or the next vector inherits them.
- A tag can point at a vector that isn't linked yet. The scan must check `linked()` before it reads the vector.
- `compacted()` on several threads gives vectors new ids in any order, so tags are copied by label.
- `m² ≤ 12 · ef · n` overflows 64 bits for a large `ef`.
- A repeated search (ADR 0005) must build its bitmap again, or it could loop on the same removed vector.

## Left out
- One prepared filter for many queries: every filtered query builds its own bitmap. Add it if profiles show the cost.
- Reading or changing the tags of a stored vector (M9.md, out of scope).

## Risks
| Risk | Answer |
|---|---|
| Building the bitmap takes longer than the search it serves | Not visible in distance counts. After step 4, a quick local timing at 1M, reported to you but not published |
| The budget slows plain search | Callgrind gate, 5% |
| File version 2 can't change after the merge | Fixtures, a test for every loader check, and fuzzing, all before the merge |
| M9a changes in review | This branch merges it again before its own PR |
