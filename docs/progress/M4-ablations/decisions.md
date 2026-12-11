# M4a: decisions

| Decision | Why | Alternative rejected |
|---|---|---|
| Counters via `search_with_stats()`, a compile-time `Stats` parameter of the search functions | Plain `search()` has no counting code; nothing stored on the index, so it stays correct with concurrent searches (M6); no special build | SPEC §9's `VINDEX_STATS` build option with "last search" counters on the index (a data race in M6) |
| Two prefetch strategies (next neighbour; all neighbours) | The 200K probe was inconsistent for next-neighbour (0.94× and 1.14×) and steady for all-neighbours (1.10×, 1.09×), both under Low Power Mode; measure both (human's choice) | Next-neighbour only (SPEC §6.1) |
| Only 6 variants built (each changes one thing) | Ablation rows need one-factor changes; 8 graph and 6 core instantiations instead of 18 | Full 2×3×3 product (compile and lint time) |
| `IndexCore<Graph>` shared by `Index` and the bench | Every variant runs the public `Index` code path, so the path is not part of the difference | A separate bench-only wrapper around the graph |
| Variant default keeps the M3 command and unit key | M3 sessions and grids stay valid and comparable | Always passing `--variant` |
| Merge fails unless variants' ids are byte-identical | Equal ids → equal recall, so equal-`ef` comparison is valid (ADR 0010 Amendment 3) | Comparing variants on the frontier (noisier, hides that they are the same search) |
| Verdict only beyond both points' spreads (a gap equal to the spread is noise) | The noise floor is 3–4% on this Mac; small effects must not be called wins | A fixed percentage threshold |
| Low Power Mode on → not citable; missing → a note | It caps CPU speed; M3b predates the field and stays citable with a note | Refusing every session without the field |
| One FAISS unit in the ablation grid | Our counters and FAISS's come from one session at the same build (M4b criterion) | Reusing M3b, which has no counters |
| Counting pass is untimed and separate | Timed passes stay identical to M3's | Counting inside the timed passes |
| `memory_bytes()` counts allocated capacity | What the process actually holds, including vector growth slack | Counting used slots only |
