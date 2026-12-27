# M11b: HTTP server, S3 copies, image and AWS deployment

## Summary
Puts the durable collections of M11a behind an HTTP/JSON server with tokens, limits, metrics and JSON logs. Snapshots are copied to S3 and can be restored. Adds a container image, a server benchmark and a small AWS deployment. Also contains the SIFT1M start-up results of M11a.

## Changes
- **`server/`**: the `vindex-server` program (ADR 0016). New dependency: cpp-httplib 0.72.0, a single header; the alternatives need more libraries (ADR 0016).
- **`src/`**: `Index::memory()` no longer waits for other calls; an index's memory can be calculated before it is allocated. No change to the search code or the file format.
- **`Dockerfile`, `release.yml`**: image for x86-64 and ARM, tested before it is published.
- **`bench/server.py`**: write speed, search speed with 64 clients, recovery time. New dependency there: `prometheus-client`.
- **`infra/`**: `ServerStack` (ADR 0017), and the region is now us-east-2.
- **CI**: fuzzing of the request parser, 200 kills over HTTP at night, the server benchmark and the deployment check on a small dataset.

## How it was tested
Local results are in `docs/progress/M11-server/results.md`.
- All C++ tests on the Mac (sanitizers, Release) and on Linux ARM (GCC); server tests under ThreadSanitizer
- 200 `SIGKILL`s over HTTP per build: no acknowledged write lost. This covers a killed process, not a power cut
- 10 minutes of fuzzing each for index files, logs and requests: no findings
- The ARM image passes its smoke test

## Still open
- [ ] CI, including the x86 image
- [ ] Server benchmark on AWS (a local run is in `results.md`)
- [ ] S3 upload, restore and reboot on AWS

## Review closely
1. `server/http_server.cpp`: the checks before a body is read.
2. `server/collection.cpp`, `run`: what the writing thread does besides writing.
3. `infra/lib/server-stack.ts`: no inbound port, and the time limit.
