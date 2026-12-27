# M11a: review notes

## Read these closely
1. `Collection::write_together`, `sync`, `start_segment` and `stop` in `server/collection.cpp`: the change to "writes stopped". A path that fails after bytes reach the log but keeps `wal_` would make the collection impossible to open.
2. `Collection::open`: the order of loading, replaying, writing the last segment again and setting damaged snapshots aside.
3. `SegmentReader::next` in `server/wal_format.cpp`: what counts as a torn write.
4. `choose()` and `crc32c_hardware()` in `src/persist/crc32c.cpp`: a wrong version on one kind of CPU would make good files look damaged there.

## Found in review, and fixed
- Nothing tested which checksum version `crc32c()` uses, and the check for weak functions skipped the ARM file.
- **Running out of memory while handling a failure left the log open.** The next write reused an LSN, was acknowledged, and the collection could not be opened again. `tests/collection_alloc_failure_test.cpp` reproduced it for a write and for a snapshot, and now fails every allocation in turn.
- A kill during a snapshot left a `.tmp` file for good.
- One test could hang on a busy machine, and one didn't test what its name said.
- GCC's `std::filesystem::directory_iterator` ends the process when it runs out of memory. Directories are now listed with system calls (found by running the tests on Linux).
- The crash test never killed a recovery that had something to repair. It now does.
- **CI found a data race in the crash test,** not in the collection: the test read its log text while the writing thread could still add to it. It now uses the `Log` helper, which has a lock. The Mac never showed it, probably because ThreadSanitizer can't see into Apple's ready-built `std::string` functions. Run ThreadSanitizer on Linux too before a push that touches threads.

## Known limits
- A list with two faults may now be refused for the other one. The message names whichever comes first.
- No test ran on a CPU without CRC instructions. The fallback itself is tested with `VINDEX_FORCE_SCALAR=1`.
- `SIGKILL` says nothing about power cuts. The order of syncs is tested with injected file calls.
- A snapshot from a newer version of the program is treated as damaged: renamed, and replaced by the older one and the log. Nothing is lost, but the name misleads.
- `SaveCrash.AKillLeavesTheOldOrTheNewFile` (M8) needs more than 10 of its 100 kills to land inside a save. With three test suites running at once it got exactly 10 and failed.

## Later
- `Collection` can't be moved, so a map of collections (M11b) needs `std::unique_ptr` and a way to build one in place.
- Logged lines are plain text for now. M11b turns them into JSON.

# M11b

## Read these closely
1. `Collection::run` and the callbacks in `server/main.cpp`: what the writing thread does besides writing.
2. `HttpServer::Impl` in `server/http_server.cpp`: the checks before a body is read.
3. `infra/lib/server-stack.ts` and `infra/scripts/setup-server.sh`: no inbound port, and the time limit.

## Found in review and testing, and fixed
- The drift check of `bench/server.py` compared a value with itself, because `vindex-bench` writes to a new name instead of overwriting. Found because both values were equal to the last digit.
- The deployment check renamed a snapshot before restoring it, which `restore` refuses. Found by running the check against a local server before any AWS run.
- **`/metrics` and `/stats` hung during a snapshot or compaction,** because counting memory waited for the index's writer lock. The sizes are now counted as they change (`IndexMemory.DoesNotWaitForASave`).
- **A snapshot whose upload was cut off by a restart was never uploaded.** The newest one is now queued again at every start.
- "Writes stopped" and similar events were logged as `info`. They are `warning` now.
- A `SIGTERM` during start-up could end with exit code 1 instead of 0.
- The check after the AWS reboot could pass on a machine that had not restarted. It now compares boot ids.
- GCC 14 in the image refused two conversions that GCC 13 and Clang accept.
- Log lines went through `std::cerr`, which has a data race in Apple's library. Found by ThreadSanitizer on the Mac; the Linux runs didn't show it.
- Waiting searches were served in no fixed order. They now go in order of arrival (`FairSemaphore`).
- **The HTTP kill test ended twice without a result** on the Mac. A client that writes to a killed server gets `SIGPIPE`, and the library ignores that signal only for servers. A small program showed the same silent end, and the test now ignores the signal. The two lost runs themselves left no exit code. `vindex-server` was never affected.

## Known limits
- Every start uploads the newest snapshot of each collection again, even if S3 already has it.
- S3 may hold copies from an older collection with the same name. The runbook says to choose by upload time.
- With one search per core, the default, the slowest requests at high `ef` wait long for a free core on the Mac. `VINDEX_SEARCHES` below the number of cores avoids it ([results](results.md)). To be measured on Linux.
- `load` in the server benchmark includes automatic snapshots, `writes` doesn't. The results file records it.
- Not run yet: the x86 image, its CI job, and everything on AWS. The real `aws` command has only been asked for its version.
