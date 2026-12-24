# M8a: save and load an index

## Summary
`Index::save(path)` writes an index to one file that a killed process can't corrupt. `Index::load(path)` checks all of it, checksums and graph structure, before using it.

## Changes
- `src/persist/`: file format version 1 (ADR 0007), CRC-32C, atomic file replacement, the checking loader.
- `Index::save` and `Index::load` for f32 and int8 indexes.
- `fuzz/` and the `fuzz` preset; a 1-minute CI job per PR and a 10-minute nightly job.
- Version 1 files in `tests/data/`, which pin the format and seed the fuzzer.
- ADR 0007 (new), one line each in ADRs 0003 and 0004, SPEC §6.7.

No new dependencies. The search code didn't change.

## How it was tested
See `results.md` in this folder.

**Not tested:** survival of a power cut; the callgrind gate and native x86, which run in CI.

## Acceptance criteria
`docs/tasks/M8.md`, M8a part: ticked except the two that need CI.

## Review closely
See `review.md`: the loader's checks, `AtomicFile::commit()`, and `save()` with the loading constructor.

## After merging
- Update `docs/PROGRESS.md`: M8a done, M8b next.
- Tick the two CI criteria. Version 1 is then frozen.
