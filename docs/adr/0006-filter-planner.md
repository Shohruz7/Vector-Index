# 0006. Filtered search: two strategies, a planner and the tag index

Status: accepted
Date: 2026-12-25 (accepted by the human the same day)

## Context
M9b adds tags and `search_filtered`. SPEC §6.6 names three strategies, a planner that picks one, and Roaring bitmaps. This ADR decides which strategies to keep, how to choose between them, and how tags are stored.

Constraints:
- A filtered search must not quietly return too few results (`docs/tasks/M9.md`, decision 7).
- A failed `add()` changes nothing, also when memory runs out.
- Searches run beside `add()`. Plain searches take no lock and must not get slower (ADR 0003, callgrind gate).
- The §12.5 benchmark is deferred, so the rule must come from **distance counts**, which are nearly the same on every machine. Counts are not times.

Notation: `n` vectors in the graph, `m` of them match the filter, `ef` is the caller's.

### What was measured
Probes on siftsmall (10K) and the first 100K vectors of SIFT1M; M 16, efC 200, 100 queries. Mean distances per query needed to reach recall@10 of 0.95. "Random" tags are spread evenly; "region" tags are the `m` vectors nearest to one point, so most queries are far from every match. Sources and full output: [`adr-0006/`](../progress/M9-deletes-filters/adr-0006/).

| n | Tags | Match | Scan | Traversal | Post-filter |
|---|---|---|---|---|---|
| 10K | random | 50% | 5,000 | **305** | 357 |
| 10K | random | 10% | 1,000 | **851** | 1,042 |
| 10K | random | 2% | **200** | 2,243 | 2,653 |
| 10K | random | 0.5% | **50** | 4,093 | 4,604 |
| 100K | random | 50% | 50,000 | **689** | 697 |
| 100K | random | 10% | 10,000 | **1,364** | 1,621 |
| 100K | random | 2% | **2,000** | 4,475 | 5,156 |
| 100K | random | 0.5% | **500** | 11,082 | 12,892 |
| 100K | region | 50% | 50,000 | **6,982** | 25,665 |
| 100K | region | 10% | **10,000** | 40,286 | 89,119 |

1. **Post-filtering never wins.** It walks the same graph, but has to guess how far to go. The accepting traversal from M9a stops when it has `ef` matches.
2. **The crossover depends on `n` and `ef`,** so no fixed percentage works. SPEC's "under 2% or under 10K ids" would scan 9,999 vectors where a traversal needs about 1,400.
3. **Where the matches are matters more than how many there are.** At 10%, region tags cost the traversal about 30 times as much as random ones. The number of matches doesn't show this in advance.

## Options

### A. Choosing a strategy
1. **Fixed thresholds** (SPEC §6.6). Simple, but wrong for most sizes (point 2).
2. **A size rule, plus a budget.** Scan if `m² ≤ 12 · ef · n`. Otherwise traverse, but stop after `m` distances and scan instead.
   - Pros: one constant; never costs more than about twice the scan, whatever the data looks like.
   - Cons: when the budget runs out, the work done so far is wasted.
3. **Learn from past queries** (keep costs per tag). Could avoid the wasted work, but adds shared state, and results would depend on history.

Switching later is cheap for all three: the choice is internal and not stored.

### B. Storing which vectors have a tag
1. **CRoaring** (decision 6 in `M9.md`). Compact and fast to combine. But its README says to halt the process if an allocation fails, and a test confirms it: `roaring_bitmap_add` crashes on a null pointer ([`croaring_oom.c`](../progress/M9-deletes-filters/adr-0006/croaring_oom.c), v5.7.1). `add()` could then not keep its promise. It is also a new dependency.
2. **A list of ids per tag, which becomes a plain bitmap** once it holds more than `capacity / 32` ids, where the bitmap is the smaller of the two.
   - Pros: no dependency; a bitmap never allocates again; undoing an add can't fail.
   - Cons: our own code to test. A bitmap covers the whole capacity even if its ids are close together, where Roaring would be smaller.
3. **Tags per vector, checked during the search.** Little memory and no index, but the number of matches is unknown, so neither the planner nor the scan would work.

Switching between 1 and 2 later is cheap: files store plain sorted id lists either way (ADR 0007, Amendment 1).

## Decision
**A2 and B2, with two strategies: traversal and scan.** Post-filtering is dropped.

**A filtered search**
1. Under a shared lock on the tag index, build a private bitmap of the matching ids. Release the lock.
2. Clear removed vectors from it and count the rest: `m`. If `m` is 0, return nothing.
3. If `m² ≤ 12 · ef · n`, scan. Here `ef` is the value the search would use, so at least `k` (and at least `rerank_k` on int8), and `n` includes removed vectors, because the traversal crosses them.
4. Otherwise traverse with the bitmap as the accept policy and a budget of `m` distances. If it runs out, scan.

- **Results are complete.** A traversal within its budget has either `ef` matches or all of them; a scan is exact. With no writer running, the caller gets `min(k, m)` results.
- **The scan** skips ids that aren't linked yet. On int8 it scans the codes and re-ranks like any other search.
- **The final check from M9a stays:** if a result was removed during the search, the whole filtered search runs again (ADR 0005).
- **Tests can force a strategy;** the public API can't. `search_with_stats` counts the distances of both when the budget runs out.

**The tag index**
- Per key and value: a list of ids or a bitmap (B2). Strings are stored once in a dictionary.
- A `std::shared_mutex` guards it. A filtered search holds it shared for step 1 only. `add()` holds it exclusively while it stores the tags, which it does before linking the vector, because that step can fail. If the insert fails later, the tags are taken out again, which needs no memory.
- In ADR 0003's order it comes last: writer gate, admission lock, tag lock. Only the first vector's `add()` holds the last two together, because that vector is linked under the admission lock. Nothing waits for another lock while it holds the tag lock, so there is still no deadlock. Plain searches don't touch it. (The accepted text said it is never held with another lock; corrected on 2026-12-26, approved with the M9b plan.)

**How good the rule is**
Distances of the planner divided by those of the better strategy for each query (a traversal counts as at most `m`), for `ef` 10, 32, 64 and 200, and matches from 0.5% to 50% ([`planner.txt`](../progress/M9-deletes-filters/adr-0006/planner.txt)):

| n | M | Worst case, random tags | Worst case, region tags |
|---|---|---|---|
| 10K | 16 | 1.20 | 1.85 |
| 100K | 16 | 1.06 | 1.98 |
| 100K | 8 | 1.28 | 1.99 |
| 100K | 32 | 1.16 | 1.97 |
| 1M | 16 | 1.27 | 1.99 |

The constant 12 was chosen on the 10K and 100K rows; the 1M row ([`planner-1m.txt`](../progress/M9-deletes-filters/adr-0006/planner-1m.txt)) is a check on data it wasn't fitted to. All of it is SIFT, 128 dims, 50 queries per row. A first try, `M / 2`, was worse: up to 1.50 on random tags.

## Consequences
- Easier: two strategies to test instead of three; no new dependency; a bound on the worst case that doesn't depend on the data.
- Harder:
  - filters that match many vectors far from the query cost up to twice the scan;
  - each filtered search builds a bitmap of `capacity / 8` bytes (125 KB at 1M) and touches every id in the lists it uses. This time isn't in the distance counts. A local, unpublished check at 1M ids on the Mac took 5 to 27 µs per filter ([results](../progress/M9-deletes-filters/results.md));
  - a tag that is different for every vector costs one small list per vector.
- Changed to match, before any code: SPEC §5 (architecture box), §6.6 and §12.5 (no post-filter curve), and in `docs/tasks/M9.md` decision 6, the "three strategies" lines and risks 4 and 7.
- Revisit if:
  - the §12.5 benchmark shows that a distance in a scan costs much less time than one in a traversal. It reads memory more predictably, which would call for a larger constant;
  - building the bitmap shows up in profiles;
  - filters need ranges or NOT.

## Interview angle
- **Q: When does filtered search fall over, and what does your planner do about it?**
  A: When the matches are far from the query: the graph walk crosses everything in between. At 100K vectors with 10% matching, that cost about 30 times as many distances as with evenly spread matches. The planner can't see this in advance, so it gives the walk a budget equal to the cost of scanning all matches, and scans if the budget runs out.
- **Q: Why no post-filtering?**
  A: It walks the same graph but must guess how many extra results to fetch. Checking the filter during the walk stops at the right moment by itself. In our measurements post-filtering never needed fewer distances.
- **Q: Why not use Roaring bitmaps?**
  A: The C library doesn't support failed allocations, and our `add()` promises to change nothing when it fails. A list that turns into a plain bitmap covers our sizes, and bitmaps don't allocate once they exist.
