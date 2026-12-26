# 0005. Delete strategy: tombstones and a rebuild

Status: accepted
Date: 2026-12-25 (accepted with the go-ahead for M9a; the text itself has not been reviewed separately)

## Context
M9 adds deletes. SPEC §6.5 asks for tombstones, and for compaction either by repairing neighbour lists in place or by a full rebuild.

Constraints:
- **Layer 0 stays strongly connected** (ADR 0012). Each node's parent edge is part of that guarantee.
- **Searches never lock, and `parent` never changes** (ADR 0003). The pruning argument depends on it.
- **An index without removals must not get slower** (callgrind gate, 5%).
- Capacity is fixed, and ids are positions in the vector slab.

## Options
1. **Tombstones, and compaction by rebuilding into a new index.**
   - Pros: the live graph is never edited, so ADRs 0003 and 0012 hold as they are. The result is an ordinary fresh build, with its recall. It also frees the capacity that removed vectors used.
   - Cons: costs a full build and the memory of a second index. The caller has to swap the indexes.
   - Cost to switch later: low. Repair could be added beside it.
2. **Tombstones, and repair in place:** re-run neighbour selection for every node that links to a removed one, then unlink it.
   - Pros: cheaper when few vectors are removed; no second index.
   - Cons: children of an unlinked node need new parents while searches run, which breaks "parent never changes". An id can't be reused until no search can still hold it, which needs a reclamation scheme. Recall after many repairs has to be shown.
   - Cost to switch later: high.
3. **Unlink at once, without tombstones.**
   - Cons: the problems of option 2 on every single delete.

## Decision
**Option 1.**

**Remove**
- One atomic bit per id, kept beside the graph, not in it. `remove(label)` takes the writer gate shared, then the admission lock: it sets the bit and frees the label. It returns `false` if the label isn't in the index, which includes a vector whose `add()` hasn't linked it yet.
- The node keeps its links and its parent. Searches walk through it.
- The label can be used again at once. The new vector gets a new id; the old slot stays used until compaction.
- Quantized and mapped indexes are read-only (ADRs 0004, 0007), so they can't remove. Tombstones made before are kept, and `quantize()` learns its scale from live vectors only.

**Search**
- The traversal counts only live vectors towards `ef`, and still expands removed ones. So it runs on until it has `ef` live results, and "`ef >= size()` is exact" still holds. SPEC's over-fetching by the tombstone ratio isn't needed.
- The check is a template parameter. With no removals, the search uses the instantiation without it.
- Results are checked once more before they are returned. Without that, a label removed and added again during a search could appear twice. If one of them has been removed, the search runs again, so overlapping removals never make it come back short. It repeats only if yet another result is removed meanwhile, so it ends.
- Upper layers only route, so they ignore tombstones. Inserts ignore them too: a new vector may link to a removed one.

**Compaction**
- `compacted(threads)` returns a new index with the live vectors in id order, and the same parameters, seed and labels. With one thread it is identical to an index built from only those vectors.
- It holds the writer gate: searches continue, writers wait. Writes made after it returns go to the old index, so **the caller must hold back or replay writes until it has swapped the indexes**.
- The library never compacts by itself. `removed()` gives the count, and M11 sets the policy.

**Counting**
- `size()` counts live vectors. Capacity in use is `size() + removed()`, plus slots lost to failed inserts.
- Automatic labels (`add_batch`, Python's `ids=None`) start at `size() + removed()`. Without removals nothing changes. After a compaction they can collide with labels in use; `add_batch` then throws and adds nothing; Python's `add` goes row by row, so rows before the collision stay.

## Consequences
- Easier: no change to the insert path, the lock rules or the spanning tree; compaction is tested by comparing it with a fresh build.
- Harder:
  - memory for two indexes while compacting;
  - M11 must hold or replay writes during the swap (its WAL can);
  - searches near many removed vectors do more work, because they cross all of them;
  - replacing vectors uses up capacity until the next compaction.
- Revisit if: rebuilds are too slow or too large for M11's collections, or search work at a 20% tombstone ratio is unacceptable.

## Interview angle
- **Q: Why not just unlink a deleted node?**
  A: Other nodes may be reachable only through it. A tombstone keeps it as a stepping stone and only hides it from results.
- **Q: How do you still get `k` results when many vectors are deleted?**
  A: The result list only accepts live vectors, so the search doesn't stop until it has `ef` of those. Fetching extra and dropping the deleted ones afterwards would need a guess at how many extra.
- **Q: Why rebuild instead of repairing the graph?**
  A: Lock-free searches rely on each node's parent never changing, and repair would change parents under running searches. A rebuild gives a graph with known recall, at the price of time and memory.
