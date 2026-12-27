# M11a: decisions

The main ones are in [ADR 0015](../../adr/0015-wal-snapshots-and-recovery.md).

- **Two details of ADR 0015 changed after the review.** Opening deletes unfinished `.tmp` files, because their names are rarely used again and a snapshot is large. `create()` syncs the parent directory before the snapshot instead of after it, so that a failure can't leave a finished collection behind.
- **After a failed compaction the next attempt waits one minute.** Otherwise every write would start another one.
- **Closing finishes the waiting writes and syncs.** It takes no snapshot.
- **A snapshot that is due after a long replay is taken at once,** not after the next write.
- **The checks that don't depend on other writes run on the caller's thread,** as does encoding the request. The writing thread only checks the free slots.
- **A request that may not fit waits for the ones before it to be applied.** They may replace or remove vectors, so only then is it known how many slots are free.
- **The writing thread alone owns a request.** A caller holds only the future, so a lost request ends in an error, never in waiting forever.
- **Faster checks instead of mapped links.** A profile showed that opening spends its time on how links are checked, not on reading them. The server opens with `load()`, which mapping would not help (ADR 0007, amendment 2).
- **The link check reuses the search's visited set** (`GenerationVisited`), which already handles its counter wrapping around.
- **`VINDEX_FORCE_SCALAR` also forces the checksum tables,** so the CI run that sets it tests them.
- **Handlers drop the log before they do anything else.** Building an error message needs memory, and that can fail too (found in review).

# M11b: decisions

The main ones are in [ADR 0016](../../adr/0016-server-protocol-and-http-library.md) and [ADR 0017](../../adr/0017-server-deployment.md).

- **The server benchmark uses raw sockets with prepared requests,** not a Python HTTP library, which would mostly measure itself. `ceiling` and `client_cpu` in each results file show how close the clients or HTTP itself were to their limit.
- **The request log is written in `set_post_routing_handler`,** not `set_logger`: the library holds one lock while its logger runs. A profile showed many threads waiting there, but removing it did not change the measured rate on the Mac.
- **`prometheus-client` is a dependency of `bench/`,** so the format's own parser reads `/metrics`. The alternative was a regular expression.
- **The deployed container uses the host's network.** With IMDSv2 and one hop, a container network can't reach the machine's role. The server listens on localhost.
- **The deployment is checked on the machine itself through SSM,** so nobody needs the Session Manager plugin. The same check runs in CI against a server just built.
- **AWS CLI from Debian 13's own packages** (version 2, signed), not a download with its own checksum.
- **The newest snapshot is also uploaded at every start,** which ADR 0016 doesn't mention ("after each snapshot"). Otherwise a restart during an upload leaves a quiet collection without a current copy. Remembering what was uploaded would save the repeat, but needs one more file that can be wrong.
- **Events have two levels,** `log` and `warn`, as two callbacks. A level parameter would have changed every test that listens.
