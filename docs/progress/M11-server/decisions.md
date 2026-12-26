# M11a: decisions

The main ones are in [ADR 0015](../../adr/0015-wal-snapshots-and-recovery.md).

- **Two details of ADR 0015 changed after the review.** Opening deletes unfinished `.tmp` files, because their names are rarely used again and a snapshot is large. `create()` syncs the parent directory before the snapshot instead of after it, so that a failure can't leave a finished collection behind.
- **After a failed compaction the next attempt waits one minute.** Otherwise every write would start another one.
- **Closing finishes the waiting writes and syncs.** It takes no snapshot.
- **A snapshot that is due after a long replay is taken at once,** not after the next write.
- **The checks that don't depend on other writes run on the caller's thread,** as does encoding the request. The writing thread only checks the free slots.
- **A request that may not fit waits for the ones before it to be applied.** They may replace or remove vectors, so only then is it known how many slots are free.
- **The writing thread alone owns a request.** A caller holds only the future, so a lost request ends in an error, never in waiting forever.
- **Handlers drop the log before they do anything else.** Building an error message needs memory, and that can fail too (found in review).
