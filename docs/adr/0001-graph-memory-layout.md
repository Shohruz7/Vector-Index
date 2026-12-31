# 0001. Graph memory layout and visited set

Status: accepted
Date: 2026-12-09 (accepted 2026-12-09)

## Context
HNSW search time is dominated by memory access: for each node popped from the candidate heap, read its neighbour list, test each neighbour against the visited set, then fetch the neighbour's vector. Two structures sit on that path in every hop:
1. **Neighbour lists.** Layer 0 holds every node with up to `M0 = 2M` links. Upper layers hold about 1/M of the nodes each, with up to `M` links.
2. **The visited set.** It's queried and inserted into for every neighbour examined, and reset for every query.

SPEC §6.1 and §12.4 want the layout compared and measured, because this is where the project's first optimisation story comes from. The milestones were reordered (2026-12-09) so that the optimised layout is built in M2 rather than retrofitted in M4. The simple versions must survive as measurable variants.

Constraints:
- `uint32_t` internal ids (SPEC §6.1).
- Capacity is fixed at construction, so a pre-allocated layer 0 is possible.
- M6 adds striped locks per neighbour list, and M8 serialises layer 0 as a section that can be mmap'd.

## Options
**Neighbour lists**
1. **Nested vectors** (`node → level → std::vector<uint32_t>`).
   - Pros: simplest; grows naturally.
   - Cons: every list is a separate heap allocation, so each hop is a pointer chase into a cold cache line. 24 B of vector header per list, plus allocator overhead. Can't be written to or mmap'd from disk as one block.
2. **Flat layer 0, sparse upper layers.** Layer 0 is one contiguous array of fixed blocks `[count: u32][M0 × u32]`, indexed by id (block = `(1 + M0) × 4` bytes, 132 B at M = 16). Upper layers stay per node (`std::vector<std::vector<uint32_t>>`, only for nodes with level ≥ 1).
   - Pros: on layer 0, where almost all hops happen, an id maps to its list by arithmetic, with no allocation and no pointer chase. It's ready for an mmap'd section (M8) and for lock striping by id (M6).
   - Cons: layer 0 is pre-allocated for `capacity` nodes. Upper layers still allocate, but they're touched rarely.
3. **Everything flat** (upper layers in an arena with per-node offsets).
   - Pros: no allocations at all.
   - Cons: more bookkeeping for structures that are visited a few times per query; little to gain.

**Visited set**
1. **`std::unordered_set<uint32_t>`.** Hashing, a node allocation per insert, and clearing per query.
2. **Bitset** (`std::vector<uint64_t>`). Compact and cache-friendly, but it needs an O(n/64) clear per query, which dominates for small `ef` on large n.
3. **Generation-stamped array** (`std::vector<uint32_t>` + a per-query epoch). "Visited" means `stamp[id] == epoch`. Reset is `++epoch`, with a full clear only when the epoch wraps. O(1) test, set and reset, at 4 B per node per searching thread.

## Decision
- **Neighbour lists: option 2, flat layer 0 with sparse upper layers,** as the default.
- **Visited set: option 3, generation-stamped array,** reused per thread (one per `Index` while single-threaded), as the default.
- **Variants for ablation.** Nested vectors (lists, option 1), and `unordered_set` and bitset (visited, options 1 and 2) are kept as **compile-time policy variants** behind the same small internal interfaces (a link store and a visited set). The public `Index` uses the defaults; tests and `vindex-bench` can instantiate the others.
- **Variants must be exact equivalents.** Every variant has to produce identical search results, and a test enforces this. M4 measures them to produce the §12.4 rows.

Why: layer 0 carries nearly all the traffic, and a fixed block per id is the cheapest possible lookup. It's also the shape M6 (striped locks) and M8 (mmap'd section) need. Keeping the simple variants costs about 100 lines and preserves the before/after measurements.

## Consequences
- Easier:
  - one predictable memory layout for layer 0 (size = `capacity × (1 + M0) × 4` B, reported in M7 memory numbers);
  - M8 can write layer 0 as one section;
  - the variant equality test is a strong regression check.
- Harder:
  - layer-0 memory is paid for the full capacity up front;
  - the variants are template policies, so the internal graph code is a template, and compile errors get longer.
- Revisit if:
  - memory at high `M` matters more than speed (consider a compressed or delta-encoded layer 0);
  - M4 shows the bitset beating the generation array at some scale (then make it the default there).

## Interview angle
- **Q: Why is a flat layer 0 faster than nested vectors?**
  A: Nearly every hop happens on layer 0. With fixed-size blocks, a node's neighbour list is at `base + id × block`: one predictable access, often already prefetched. With nested vectors, every list is its own heap allocation, so each hop chases a pointer into a cold cache line.
- **Q: Why a generation counter instead of clearing a bitset?**
  A: Clearing is O(n) per query even though a query only touches a few thousand nodes. A stamped array makes reset O(1) (`++epoch`) and only clears everything when the 32-bit epoch wraps, about once per 4 billion queries.
- **Q: How did you prove the optimisation didn't change results?**
  A: The old structures are kept as compile-time variants, and a test asserts every variant returns identical results on the same graph. The M4 benchmark then measures the speed difference at unchanged recall.

## Amendment 1 (M6, 2026-12-23): fixed upper-layer blocks
For concurrent readers (ADR 0003), a node's upper-layer lists are no longer growable vectors. Each node with level ≥ 1 owns one block of `level × (1 + M)` words, allocated when the node is added and never moved. Level-0 nodes now pay an 8 B pointer instead of a 4 B slot: 4 MB more per million vectors.

## Amendment 2 (M12b, 2026-12-30): prefetch every neighbour by default
The SIFT1M ablation ran on both cloud machines (M = 16, efC = 200, three paired rounds, no drift flagged). QPS against no prefetch at equal `ef`, over ef 32 to 128, with identical ids:

| Change from flat, generation, no prefetch | c7i (AVX-512) | c7g (NEON) |
|---|---|---|
| Prefetch all neighbours | 1.001 to 1.056 | 1.298 to 1.360 |
| Prefetch the next neighbour | 0.999 to 1.045 | 1.297 to 1.352 |
| Bitset visited set | 0.980 to 1.041 | 0.984 to 1.010 |
| Unordered visited set | 0.625 to 0.660 | 0.729 to 0.814 |
| Nested links | 0.848 to 0.899 | 0.889 to 0.907 |

Build time with all neighbours prefetched: 0.99× on c7i, 0.78× on c7g.

- **Prefetch: all neighbours is the new default.** It is much faster on c7g and not measurably different on c7i. It never changes results. Results from commit `814b154` and earlier were measured without it.
- **Visited set: generation stays.** The bitset is no faster beyond the noise at most settings.
- **Links: flat stays.**

Files: `bench/results/sweep-sift1m-sift1m-ablation-c7i.2xlarge-20261230-814b154.json` and `bench/results/sweep-sift1m-sift1m-ablation-c7g.2xlarge-20261230-814b154.json`.
