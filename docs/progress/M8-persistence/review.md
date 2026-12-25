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
