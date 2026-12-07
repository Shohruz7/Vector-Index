# Progress: Vector-Index

**Current task:** `docs/tasks/M1.md` (status: not started)

## Done
- Starter kit committed (agent setup, SPEC, CI, compiling C++20/CMake scaffold)

## Next
1. M1 needs no ADRs: read `docs/tasks/M1.md`, then `/milestone M1`
2. During or right after M1: write ADR 0011 (C++ conventions: error handling, ownership, raw-pointer rules)
3. Before M3: write ADR 0010 (benchmark methodology)

**Tier cut line:** Tier 1 (M1–M7) is everything the resume bullet needs. See SPEC §14.

## Decisions log
| Date | Decision | ADR |
|---|---|---|

## Open questions for the human
-

## Later / ideas (not in scope yet)
-

## Resume numbers
Placeholders on the resume until measured. Fill from results files only.

| Resume claim (placeholder) | SPEC | Real value | Results file | Date |
|---|---|---|---|---|
| 0.95 recall@10 at 8K QPS | §12.1 | | | |
| within 15% of hnswlib | §12.1 | | | |
| 4× less memory | §12.3 | | | |
| (Tier 2) 200 SIGKILL crash tests, 0 lost writes | §6.8 | | | |
| (Tier 2) 1M-vector mmap cold start X ms | §12.6 | | | |
