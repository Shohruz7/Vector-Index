# M11a: durable collections, and faster opening of saved indexes

## Summary
Adds `Collection`, a durable wrapper around `Index` for the coming server: a write-ahead log with group commit, snapshots, recovery and compaction. Saved indexes also open faster, with every check kept. No HTTP yet (M11b).

## Changes
- **`server/`**: log format, log files and `Collection`. One thread writes; in `durable` mode a write is acknowledged only after a sync that covers it (ADR 0015).
- **`src/persist/`**: append-only files, a lock file and directory listing. The link checks no longer copy and sort every list. CRC-32C uses SSE4.2 or the ARM CRC instructions, chosen at run time, with the tables as fallback (ADR 0007, amendment 2).
- **CI**: a nightly job with 200 kills, fuzzing of the log reader, and lint for `server/` and the ARM files.
- No change to the index file format, the public API or the search code. No new dependency.

## How it was tested
Local results are in `docs/progress/M11-server/results.md`.
- 602 of 602 C++ tests in the sanitizer and the release build; 598 of 598 under ThreadSanitizer
- Linux, GCC, in containers: 604 of 604 on ARM, 605 of 605 on emulated x86
- 200 `SIGKILL`s per build: no acknowledged write lost. This covers a killed process, not a power cut
- 10 minutes of fuzzing each for the index file and the log reader: no findings
- Old and new loader gave the same verdict on 60,000 generated files

## Acceptance criteria
All M11a criteria in `docs/tasks/M11.md` are met, except:
- [ ] `make lint` and `make test` in CI
- [ ] Callgrind gate in CI
- [ ] SIFT1M start-up run on a quiet machine

## Review closely
1. `Collection::write_together`, `sync`, `start_segment` and `stop` (`server/collection.cpp`): a failure must stop further writes.
2. `Collection::open`: the order of the recovery steps.
3. `IndexFile::check_links` (`src/persist/index_file.cpp`): it must refuse the same files as before.
