# M8a: review notes

## Read closely
1. `src/persist/index_file.cpp`, the checks in `IndexFile`. The graph code trusts them completely: in Release its own asserts are gone.
2. `AtomicFile::commit()` in `src/persist/posix_file.cpp`: write, sync, rename, sync the directory. The order is the whole crash-safety argument.
3. `save()` and the loading constructor in `src/index_core.hpp`: the writer gate, id gaps, and `next_id_` instead of `ids_end()`.

## Known limits
- The `SIGKILL` test proves the order of steps, not survival of a power cut.
- CRCs catch damage, not tampering.
- `save()` rewrites the whole file, needs room for a second copy, and makes writers wait.
- If only the directory sync fails, `save()` throws with the new file already in place.
- Another program truncating the file of a loaded int8 index crashes the process (`SIGBUS`).
- Padding inside vector rows is covered by the CRC only.
- No test saves an index right after a rolled-back insert (`ids_end()` one more than `next_id_`). The reviewer raised it.

## Watch for
- A new graph invariant needs a matching check in the loader, a new version and a new fixture.
- Version 1 is frozen once M8a merges.

## Later
- Nothing beyond M8b, which is in `docs/tasks/M8.md`.

# M8b: review notes

## Read closely
1. `create_new()` in `src/persist/posix_file.cpp`: why `save()` never empties an existing `.tmp`.
2. `search_impl` and `save()` in `src/index_core.hpp`: where the rows come from, and the checksum comparison that stops damaged rows from being saved as good ones.
3. `dist_to` in `src/graph/hnsw.hpp`: the only place where a search turns NaN into +infinity (re-ranking has its own).

## Known limits
- `open_mmap()` doesn't notice damaged f32 rows. Only `load()` or a later `save()` does.
- Truncating a mapped file kills the process (`SIGBUS`), as does a disk read error.
- The links are still read and checked at open, so opening isn't instant on a large index.
- Python can't quantize or re-rank. It searches an int8 file without re-ranking.
- After `purge`, the benchmark program's own code is also read from disk during a cold sample.

## Later
- M11 maps the links too (decided 2026-12-25). It needs a safe way to use links that were not checked at open, and an amendment to ADR 0007.
- Reading the f32 rows ahead in the background after `open_mmap()`: the first 1,000 queries after a cold start take about a second.
