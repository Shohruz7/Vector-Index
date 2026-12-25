# 0012. Guaranteed reachability on layer 0

Status: accepted
Date: 2026-12-09 (accepted 2026-12-09)

## Context
HNSW's neighbour-selection heuristic (Algorithm 4) prunes a neighbour's list when a new link overflows it. Pruning can remove the only path to a node, and then that node is **unreachable**: no search can ever return it, whatever `ef` is. hnswlib accepts this. It's rare on real data, but more likely with duplicate vectors, small `M` and adversarial insert orders, which are exactly what RapidCheck generates. The human decided (2026-12-09) that reachability is a hard invariant of this index.

What "reachable" must mean: search descends the upper layers, then explores layer 0 **from whatever node the descent ended at**, not from a fixed root. So the guarantee needed is that **layer 0 is strongly connected**: every node can be reached from every node. Upper layers only route, so they need no guarantee.

This departs from SPEC §4 ("implement exactly"), which is why it needs an ADR.

## Options
1. **Accept it, as hnswlib does.** Measure and report unreachable nodes.
   - Pros: the reference algorithm, so M3 compares identical graphs.
   - Cons: no guarantee; recall has a hidden ceiling; the invariant test would have to be weakened.
2. **`keepPrunedConnections`** (the paper's option): fill spare slots with pruned candidates.
   - Pros: in the paper.
   - Cons: makes orphans rarer but doesn't prevent them; changes the degree distribution for every node.
3. **Protect a node's last incoming link.** Track in-degree on layer 0 and never prune a node's last in-link.
   - Cons: **insufficient.** Two nodes that only link to each other each have in-degree ≥ 1, yet both can be cut off from everything else. In-degree is a local property; reachability is global.
4. **Periodic repair.** BFS from the entry point, and reconnect unreachable nodes.
   - Pros: exact after each pass.
   - Cons: O(n) per check. Between passes the guarantee doesn't hold, and an incremental index is searched at any time.
5. **A protected bidirectional spanning tree.** Every node except the first gets a *parent*: one of its layer-0 neighbours, chosen at insert time. Both edges, `child → parent` and `parent → child`, are protected and never pruned.
   - Pros: the tree spans all nodes and has edges in both directions, so layer 0 is strongly connected (walk up to the root, then down). That holds after every insert, with no global pass.
   - Cons: a few slots per list are pinned and not chosen by the heuristic. The graph differs slightly from hnswlib's.

## Decision
**Option 5, a protected bidirectional spanning tree on layer 0.**

Mechanism:
- **State:** `parent[id]` (4 B per node; none for the first node) and `children[id]` (a count, 4 B per node).
- **Protected edges need no flags.** The edge `a → b` is protected iff `parent[b] == a` or `parent[a] == b`.
- **Choosing the parent.** When inserting `q`, its parent is the **closest** candidate from its layer-0 search result whose `children` count is below the cap `c = M0 / 2`. In normal data that's simply `q`'s nearest neighbour, which the heuristic keeps anyway.
- **Fallback.** If every candidate is at the cap, scan all nodes for the nearest one below the cap. Such a node always exists: there are `n − 1` tree edges, so at most `(n − 1) / c < n` nodes can be at the cap.
- **Pruning.** A list keeps all its protected entries first, at most `c + 1 ≤ M0` of them (its children plus its own parent). The heuristic fills the remaining slots from the other candidates.
- **Unchanged:** upper layers, and the rest of SPEC §4.

## Consequences
- Easier:
  - recall has no hidden ceiling from orphans;
  - the property test can check strong connectivity after every insert, with BFS forward and backward from the entry point;
  - a good, explainable story about a known HNSW weakness.
- Harder:
  - 8 B per node of extra state;
  - pruning code has a protected-first step;
  - M3 must state that this index's graph differs from hnswlib's in this respect;
  - **M9 deletes:** a tombstoned node stays in the graph (SPEC §6.5), so the tree survives. A compaction that physically removes nodes must re-parent their children. That goes into the ADR for deletes.
- Revisit if: M3 shows the pinned slots measurably cost recall or QPS at equal parameters. Then consider protecting only `child → parent` plus a repair-on-prune check.

## Interview angle
- **Q: Can HNSW lose nodes?**
  A: Yes. The pruning heuristic can remove a node's last incoming path, and then no query can ever return it. hnswlib accepts that; this index guarantees layer 0 stays strongly connected.
- **Q: Why not just make sure every node keeps one incoming link?**
  A: In-degree is local and reachability is global. Two nodes pointing only at each other both have in-degree 1 and are still unreachable. You need a global structure, and a spanning tree whose edges are never pruned is the cheapest one that's maintained incrementally.
- **Q: What does the guarantee cost?**
  A: 8 bytes per node, and a few pinned slots per neighbour list (usually 1–2 of 32), chosen as the nearest neighbour, which the heuristic would have kept anyway. The M3 sweep measures whether recall or QPS moves.

## Amendment 1 (M6, 2026-12-23): several writers
With parallel inserts (ADR 0003) the guarantee holds after every single list update, not only after every insert:
- A child slot is taken with compare-and-swap before the edge is made, so the cap holds.
- `parent[id]` and the node's own lists are written before any other thread can see the node, and the parent links to it first.
- A node can't be chosen as a parent until its own parent links to it. Until then it counts as full.
- **Fallback:** other inserts may hold slots of nodes that aren't linked yet, so for a moment every linked node can be at the cap. The scan then retries. It always ends, because an insert that holds a slot can no longer fail and its node soon offers new slots.
- A parent can now have a larger id than its child, because ids are handed out before nodes become visible.

## Amendment 2 (M9, 2026-12-25): deletes
A removed vector's node keeps its links, its parent and its children, so the tree and the guarantee are unchanged. Compaction builds a new graph with its own tree instead of giving children new parents (ADR 0005).
