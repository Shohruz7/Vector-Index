# M11b plan: HTTP server, S3, image, benchmark, AWS deployment

Status: **approved 2026-12-26,** with the AWS deployment added by the human the same day. Task: [M11](M11.md), M11b. ADR 0016.

Branch `task/M11-server`. One PR at the end, together with the start-up measurement of M11a.

## Changes to existing code
- **`Collection`:** access to its parameters, search counts and memory; reports sync and snapshot times and each new snapshot; `restore()`.
- **`src/index_core`:** the memory of an index, calculated before it is allocated.
- **`src/persist/`:** a helper that runs a child process, for the `aws` CLI.
- **New dependency:** cpp-httplib v0.72.0, pinned by commit (reason and alternatives in ADR 0016).

## Steps (each with its tests and its own commit)
1. **`Collection` additions and restore.** A restored snapshot has the same contents and accepts writes. The calculated memory matches `Index::memory()`.
2. **JSON, names and error table,** without a socket. Every limit is tested just above its value. A fuzz target for the request parser.
3. **Settings, tokens and all collections together:** start, `PUT`, the memory limit, a damaged collection beside healthy ones.
4. **HTTP server and the `vindex-server` program.** Every endpoint and error over a real socket; `SIGTERM`; a client that disconnects; a second server on the port.
5. **Metrics and logs.** Read by a Prometheus parser. A test searches logs and errors for the tokens.
6. **Crash test over HTTP:** 200 kills in `nightly.yml`, a short run on every PR.
7. **S3 upload** against a fake `aws` command: retries, a snapshot replaced during its upload, a restore from the copy. Runbook.
8. **Container image** for both architectures, with a smoke test in CI: create, write, search, restart, search.
9. **Benchmark script `bench/server.py`** (SPEC §12.6), tried on siftsmall. **Ask before the real run.**
10. **`ServerStack` in CDK** (SPEC §8.2): code, snapshot tests and `cdk-nag`, and a runbook to deploy, check, collect results and destroy. Its design needs an ADR, accepted before the code.
11. **Final checks:** all suites, ThreadSanitizer on Linux, 200 kills, 10 minutes of fuzzing, lint, the `reviewer` subagent, notes.

## One deployment
AWS is used once, for everything that needs it: the M12b benchmark sessions, the server benchmark, a real S3 upload and restore, and the running server. So steps 1 to 11 are finished and tested locally first. **Nothing is deployed without the human's approval at that moment,** with the expected cost.

## Risks
- **Races between requests, compaction and shutdown:** steps 3 to 7 run under ThreadSanitizer on Linux, because the Mac missed one before.
- **A single deployment finds all AWS problems at once.** The runbook starts with a cheap siftsmall check of every part before the long sessions.
- **The fake `aws` proves neither permissions nor multipart uploads.** The real upload and restore during the deployment do.
- **HTTP cost hides the search speed:** its numbers are reported apart from the library's.
