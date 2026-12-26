# 0003. Concurrency model and lock ordering

Status: accepted
Date: 2026-12-23 (accepted 2026-12-23)

## Context
M6 adds parallel builds and searches that run during inserts. Today everything assumes one thread. `docs/tasks/M6.md` lists the eight places that break.

Constraints:
- **Reachability stays guaranteed** (ADR 0012): layer 0 is strongly connected at all times. hnswlib gives no such guarantee, so its design can't simply be copied.
- **Single-thread speed:** insert and search may grow by at most 5% instructions (callgrind gate), and `threads = 1` must build the same graph as today.
- **ThreadSanitizer must report nothing**, so "harmless" races are not allowed.
- Capacity is fixed up front, so vectors and layer-0 blocks never move.
- No deletes until M9. One developer.

## Options
How a reader reads a neighbour list while a writer may change it:

1. **Lock the node, copy its list, unlock.** What hnswlib does while building.
   - Pros: simple to reason about; a reader always sees a complete list.
   - Cons: two atomic operations and a copy per node visited, for every search, even with no writer. Popular nodes become contention points.
   - Cost to switch later: low, inside the link store.
2. **Read the list word by word with atomic loads; only writers lock.**
   - Pros: readers never wait and never block writers. An acquire load is an ordinary load on x86 and one cheap instruction on ARM.
   - Cons: a reader can see a mix of the old and new list. Every entry must therefore be a valid id on its own.
   - Cost to switch later: low, same boundary.
3. **One reader-writer lock for the whole index.**
   - Pros: trivial.
   - Cons: no parallel build, and an insert stops every search. Fails the goal of M6.
4. **Copy-on-write lists with deferred freeing** (epochs or RCU).
   - Pros: readers always see a complete list, without locks.
   - Cons: an allocation per list change and a memory-reclamation scheme to write and prove. Loses the flat layer 0 (ADR 0001).
   - Cost to switch later: high.

## Decision
**Option 2**, accepted by the human on 2026-12-23. Searches outnumber inserts, and HNSW search is approximate anyway: missing one link for a moment costs a little recall, not correctness.

**Locks**
- **Link locks:** a fixed array of `std::mutex`, chosen by `id % count` (SPEC §6.4). A writer holds one while it reads, recomputes and rewrites one node's list.
- **Admission lock:** one mutex for the short step that checks the label and capacity, reserves the id and draws its level. Ids and levels are therefore paired the same way whatever the thread count.
- **Writer gate:** a `std::shared_mutex`. `add` holds it shared, `add_batch` holds it exclusively for the whole batch, so no other writer can take a label or capacity that the batch has already checked. Searches never touch it. (Added with the M6 plan, approved by the human on 2026-12-23.)
- **Order:** the writer gate first, then at most one of the other locks at a time. Nobody waits for the gate while holding another lock, so deadlock is impossible. `add_batch`'s workers don't take the gate: the calling thread holds it for them.

**Storage**
- Layer 0 keeps its flat blocks. Every word (count and ids) is a `std::atomic<std::uint32_t>`, read with acquire and written with release; the count is written last. (The draft said `std::atomic_ref`; plain atomics give the same loads without `const_cast`.)
- An upper-layer list gets fixed-size storage when its node is admitted, before any other thread can see the node. Nothing a reader can reach is moved or freed.

**Insert, in this order**
1. Admit: reserve the id and level, then store the vector and label.
2. Search for neighbours without locks. This is where memory is allocated and exceptions can happen.
3. Reserve a parent: take the nearest candidate whose child count is below the cap, using compare-and-swap. Store `parent[id]`, which never changes afterwards.
4. Write the new node's own lists, including the edge to its parent. No other thread can see the node yet.
5. **Link the parent to the node first.** Then link the other neighbours, layer 0 before the upper layers. Each link is recomputed from the current list under that node's lock, so no other thread's link is lost.
6. If the node's level is above the current top, update the entry point: id and level packed in one `std::atomic<std::uint64_t>`, by compare-and-swap.

**Why layer 0 stays strongly connected**
- A node can first be found through its parent's list (step 5). By then both tree edges exist: node → parent from step 4, parent → node from step 5.
- Pruning keeps every entry `x` of node `n` where `parent[x] == n` or `parent[n] == x`. `parent[x]` was stored before `x` appeared in any list and never changes, so the check can't race.
- So after every single list update, each visible node has tree edges in both directions to a node that was already visible, back to the first node. This is ADR 0012's argument applied per list update instead of per insert.
- The child cap holds because the count is reserved before the link is made.

**What callers get**
- `search` is safe from any number of threads, also while `add` or `add_batch` runs.
- A quantized index (M7, ADR 0004) is read-only. `quantize()` takes the writer gate, and the caller must keep every other call out while it runs, as for a move.
- `save()` (M8, ADR 0007) takes the writer gate exclusively, so no insert is half done in the file. Searches continue; writers wait until the file is on disk.
- `remove()` (M9, ADR 0005) takes the writer gate shared and then the admission lock, and sets one atomic bit. `compacted()` takes the gate exclusively, like `save()`. Neither changes the graph, so `parent` still never changes.
- Tags (M9, ADR 0006) have their own reader-writer lock, last in the order. `add()` holds it exclusively for a moment to store or take back tags, a filtered search holds it shared to read them. This is the one exception to "at most one other lock": the first vector's tags are stored under the admission lock. Nobody waits for a lock while holding the tag lock. `search()` doesn't take it. The standard makes no promise of fairness, so many filtered searches at once could delay a tagged `add()`, and with it a waiting `save()` or `add_batch()`; each holds the lock only while it builds its bitmap.
- A failed `add()` can give its id back, and the next vector gets it. A filtered search that had already listed the id for its tags then starts again, or it could return a vector that doesn't match. A counter of such ids tells it.
- Each search borrows scratch (visited array, query buffer) from a pool. Allocating it per search is not an option: at 1M vectors the visited array is 4 MB.
- A result always has a complete vector, label and correct distance. A vector whose insert is still running may or may not be returned.
- During inserts, a search may miss a link that is being moved within a list. "`ef >= size` is exact" holds only when no insert is running.
- If an insert runs out of memory in step 2, the graph is unchanged. The id is given back if it was the last one reserved; otherwise that slot of capacity is lost.

## Consequences
- Easier: searches never wait; one short lock-order rule; the kernels and flat layout stay as they are.
- Harder:
  - the order of steps 3 to 5 is load-bearing and must be commented and tested;
  - parallel builds aren't reproducible, because thread timing changes which nodes see each other;
  - two similar vectors inserted at the same moment may miss a link to each other, which can cost a little recall;
  - every buffer needed in step 5 must be reserved in step 2, so that linking can't fail halfway;
  - ADR 0012 needs an amendment pointing here, and ADR 0001 a line on upper-layer storage.
- Revisit if:
  - 8-thread builds lose more than 0.01 recall on siftsmall on average over 5 builds, or more than 0.02 in any one (approved by the human on 2026-12-23; the first version said 0.01 for a single build);
  - the callgrind gate or before/after timings show a single-thread cost above 5%;
  - lock contention limits build speedup (then use more locks, or one per node);
  - M9's deletes need to change `parent` (then the "never changes" rule breaks, and the pruning argument must be redone).

## Interview angle
- **Q: How can readers go without locks while writers change the same list?**
  A: Every word is read atomically, and an id is published only after its vector, parent and own links are written. A reader may see a mix of old and new entries, but each one is a valid, complete node. Search is approximate, so a briefly missing link costs a little recall and never a crash or a wrong distance.
- **Q: How do you rule out deadlock?**
  A: Writers first take a gate, shared for single adds and exclusive for a batch. After that a thread holds at most one lock at a time: lock one neighbour, recompute its list, write, unlock. Nobody waits for the gate while holding another lock, so no cycle can form.
- **Q: How do you know no node is lost when several threads prune at once?**
  A: Each node has a parent that is fixed before the node becomes visible, and the edges between them are never pruned. The parent is linked first, so from the moment anyone can find a node, it is connected both ways to the rest of the graph.
