# M4a: review

Reviewer subagent on `git diff main...HEAD`: 2 blocking, 5 should-fix, 7 nits. All blocking and should-fix items fixed; nits fixed or recorded below.

## Fixed
- **B1** Plain path not enforced: `IndexCore` now calls the graph's 3-argument `search()`; spy-graph test (`PlainSearchPath`) fails to compile if a non-counting call reaches the counting overload (mutation-checked); `PlainStats == NoStats` and `sizeof(Index) == sizeof(void*)` asserted. Sizes vs `main` (Apple clang, arm64): graph 2,808 B, nested graph 2,752 B, `Index` 8 B, unchanged.
- **B2** Prefetch builtin outside `src/distance/`: moved to `src/distance/prefetch.hpp` with a `// SAFETY:` comment.
- **S3** Verdicts below the noise floor: floor = max(0.04, default's start-to-end change); the default runs again after each build's variants (`default-end` unit).
- **S4** Low Power Mode unreadable on macOS is now not citable; `powermode N` parsed.
- **S5** Variant check walks the grid's ef values; variant units must report their variant; failure paths tested.
- **S6** Counter definitions checked against FAISS 1.16.1 source: same rules, except vindex counts the entry-point distance (+1/query). Documented in `bench/SCHEMA.md` and the report.
- **S7** "Ratios unaffected by Low Power Mode" reworded as likely but not measured.
- Nits: hnsw.hpp instantiation comment; `peak_rss_bytes` null on failure; schema checks variant values; M4b duration (about 70 min).

## Read closely
- ADR 0010 Amendment 3 now also defines the noise floor and the closing default run: an extension of what the plan approved. Accept or edit.
- `src/index_core.hpp` `search_impl` (plain vs counting dispatch); `bench/analyze.py` `ablation()`.

## For M4b's write-up
- `NextNeighborPrefetch` prefetches `list[i+1]` even if already visited; hnswlib also prefetches the visited-array entry. Note the difference.
- `vindex-bench` now measures `IndexCore<DefaultGraph>` directly (no pimpl hop): don't compare M4 default QPS one-to-one with M3b's vindex numbers without saying so.
- Low Power Mode and power are sampled once per invocation, at start.
- Lint now takes about 520 s locally (about 300 s before M4): the extra instantiations.
