# 0016. Server protocol, HTTP library and operation

Status: accepted
Date: 2026-12-26 (accepted 2026-12-26)

## Context
M11a built `Collection`, which loses no acknowledged write (ADR 0015). M11b puts it behind a network API. This ADR picks the protocol and the HTTP library, and fixes what clients and operators can rely on: status codes, limits, tokens, start, stop and copies in S3.

Constraints:
- **Load:** 64 clients at once (SPEC §12.6). A search is computing, not waiting, so more running searches than cores don't help.
- **A write waits** for its group's sync and for the graph, and at worst for a snapshot. A thread that waits is acceptable at this scale.
- **Everything runs under ASan, UBSan and TSan,** with dependencies pinned through FetchContent. One developer.
- **`server/` has no raw pointers** (AGENTS.md).
- The endpoints are in SPEC §6.8. TLS, rate limiting and user accounts are out of scope ([`tasks/M11.md`](../tasks/M11.md)).

Facts found while writing this (2026-12-26):
- **cpp-httplib v0.72.0, read in its source and tried on localhost:**
  - Each open connection holds a worker thread. A mode without that exists, but is marked experimental.
  - When all threads are busy and its queue is full, it closes new connections without an answer.
  - It sets `SO_REUSEPORT`. A second server could bind the same port, and requests then went unanswered.
  - It decodes `%2F` before it matches routes.
  - A handler can refuse a request before the body is read.
  - `stop()` let a running request finish.
- **It has 23 published security advisories,** most of them from 2026. All are fixed in v0.72.0.
- **Each running search holds 4 bytes per slot of the index** (`GenerationVisited`). 64 at once on 1M vectors take 256 MB (calculated).
- **A snapshot file alone can't be opened.** ADR 0015 requires the log segment after it, and refuses if it is missing.

## Options
1. **HTTP/JSON with cpp-httplib.** One header, blocking, one thread per connection.
   - Pros: no other dependency; plain handlers that call `Collection` directly; its thread model is easy to check with TSan; `curl` is enough as a client.
   - Cons: the number of threads limits the number of connections; many past security fixes, so the pin needs attention; JSON is large and slow to parse for vectors.
   - Cost to switch later: low, if handlers don't use its types beyond one file.
2. **HTTP/JSON with Drogon.** An asynchronous framework.
   - Pros: few threads serve many connections; routing and filters included.
   - Cons: requires jsoncpp, libuuid and zlib, besides its own network library; a second JSON library next to ours; `Collection` blocks, so writes would need a thread pool anyway.
   - Cost to switch later: high, because callbacks shape every handler.
3. **HTTP/JSON with Boost.Beast.** HTTP parsing on top of Boost.Asio.
   - Pros: exact control; widely used.
   - Cons: by its own description not a server. Routing, limits and thread handling would be ours, and Boost becomes a dependency.
   - Cost to switch later: moderate.
4. **gRPC.** Binary messages from a schema.
   - Pros: compact vectors; generated clients; streaming.
   - Cons: a very large dependency (protobuf, abseil and more) in every sanitizer build; no `curl`; `/health` and `/metrics` still need HTTP.
   - Cost to switch later: low as an addition. SPEC keeps it as a stretch goal.

## Decision
**Option 1: HTTP/JSON with cpp-httplib,** pinned to the commit of v0.72.0, without TLS or compression. At 64 clients the thread per connection costs little, and it is by far the smallest dependency. JSON is parsed with nlohmann/json, which the project already pins.

Only `server/http_server.cpp` includes `httplib.h`. Handlers take and return our own types, so most tests need no socket and the library can be replaced.

### Requests and answers

| Request | Token | Body | Success |
|---|---|---|---|
| `PUT /collections/{name}` | write | `dims`, `capacity`; optional `metric`, `m`, `ef_construction` | 201; 200 if it exists with the same parameters |
| `POST /collections/{name}/points` | write | `{"points": [{"id", "vector", "tags"}]}` | 200 `{"upserted": n}` |
| `DELETE /collections/{name}/points` | write | `{"ids": [...]}` | 200 `{"processed": n}`; unknown ids are ignored |
| `POST /collections/{name}/search` | read | `vector`; optional `k` (10), `ef` (64, at least `k`), `filter` | 200 `{"results": [{"id", "distance"}]}` |
| `POST /collections/{name}/snapshot` | write | none | 200 `{"lsn": n}` |
| `GET /collections/{name}/stats` | read | none | 200 |
| `GET /metrics` | read | none | 200, Prometheus text |
| `GET /health` | none | none | 200 `{"status": "ok"}` |

- **Tags and filters look as in Python:** `{"lang": "en", "year": [2025, 2026]}`. A list means several tags, or any of these values in a filter. Values are strings or integers from 0.
- **Ids are JSON integers up to 2⁶⁴ − 2.** JavaScript loses precision above 2⁵³; the documentation says so.
- **Unknown fields are an error,** so a misspelt `ef` doesn't pass silently.
- **`PUT` can be repeated,** because a client can't know whether a request without an answer arrived.

**Errors** are `{"error": {"code", "message"}, "request_id"}`. Clients should use `code`, which doesn't change. One function maps exceptions to it:

| Status | `code` | When | Was anything written? |
|---|---|---|---|
| 400 | `invalid_request` | bad JSON, field, vector, name or limit | no |
| 401, 403 | `unauthorized`, `forbidden` | no or wrong token; read token on a write | no |
| 404 | `not_found` | no such collection or path | no |
| 409 | `exists` | `PUT` with other parameters | no |
| 411 | `length_required` | body without `Content-Length` | no |
| 413 | `too_large` | body over the limit | no |
| 503 + `Retry-After` | `compacting` | `Unavailable` | no |
| 503 | `writes_stopped` | `WritesStopped` | **unknown** |
| 503 | `collection_unavailable` | the collection couldn't be opened at start | no |
| 507 | `collection_full` | `CollectionFull` | no |
| 507 | `storage_failed` | `IoError`, such as a full disk | no |
| 500 | `internal` | anything else; the details only go to the log | unknown |

After `writes_stopped`, repeating the request once the server is restarted is safe, unless another client changed the same id.

### Limits
Checked before the work they protect against. The defaults are choices, not measurements.

| Limit | Default | Why |
|---|---|---|
| Body | 32 MiB; 1 MiB for searches | the parsed form can be several times larger |
| JSON nesting | 8 | small brackets otherwise become large structures |
| Points or ids per request | 10,000 | one request holds up its whole group |
| `k`, `ef` | 1,000 and 4,096 | an expensive search |
| Dimensions | 4,096 | |
| Collections | 64 | each has a thread |
| Reserved memory, all collections | 4 GiB, `VINDEX_MAX_MEMORY` | see below |

- **A `PUT` is refused before anything is allocated** if its vectors, links and search memory at full capacity exceed what is left of `VINDEX_MAX_MEMORY`. The size is calculated beside the code that allocates, and a test compares the two.
- **A compaction needs a second copy of its collection** on top. The operator has to leave room for the largest one.
- Collections that exist are opened even if they exceed the limit. Lowering a setting must not make data unreachable.

### Names
`[a-z0-9][a-z0-9_-]{0,63}`, and the directory has the same name. No upper case, because macOS doesn't tell the two apart.

The check runs on the raw request target, before the library decodes it: under `/collections/`, a path with any other character (such as `%` or `.`) or an empty part is a 400.

### Tokens
- `VINDEX_READ_TOKEN` and `VINDEX_WRITE_TOKEN`, sent as `Authorization: Bearer`. The write token can also read. The server doesn't start unless both are set, differ, and have at least 16 characters.
- **They are checked before the body is read,** and before routing, so an unknown path without a token is a 401.
- The comparison takes the same time wherever the tokens differ. Tokens are never logged and never passed to the `aws` process.
- **No TLS.** The server listens on `127.0.0.1:8080` unless `VINDEX_LISTEN` says otherwise. Anywhere else, a proxy with TLS has to be in front, or the tokens travel in the clear.

### Threads
- **80 threads for connections,** a setting. This covers 64 clients with some to spare. A slow client holds one until the 5 s read timeout.
- **As many searches at once as there are cores,** a setting; others wait. This bounds the 4 bytes per slot and running search.
- Each collection has its writing thread (ADR 0015). One more thread uploads to S3, and the main thread waits for signals.
- `SO_REUSEADDR` replaces the library's `SO_REUSEPORT`, so a second server on the port fails to start. `TCP_NODELAY` is on.

### Start and stop
- Settings come from `VINDEX_*` environment variables only. A bad or unknown one stops the start with a message.
- The server opens all collections, then listens. **A collection that can't be opened doesn't stop the others:** its requests get `collection_unavailable`, the reason is logged, and a metric counts it. A directory from an unfinished `PUT` is ignored, and the `PUT` can be repeated.
- **`SIGTERM` or `SIGINT`:** stop accepting, finish running requests, sync and close the collections, exit with 0. A snapshot or compaction in progress is finished first. If the container runtime loses patience and kills the server, that is the case ADR 0015 covers.

### Metrics and logs
- The metrics of SPEC §6.8, labelled by collection, written by hand. New ones: HTTP requests by route and status, stopped collections, collections that couldn't be opened, and upload failures.
- **Every search over HTTP uses `search_with_stats()`,** because `vindex_search_visited_nodes` needs its counts. The benchmark has to show what this costs.
- One JSON object per line on standard error, with time, level, request id, route, status and duration. No bodies, tokens or vectors. The request id is made by the server and also sent as `X-Request-Id`.

### Copies in S3
- On if `VINDEX_S3_URL` is set (`s3://bucket/prefix`). After each snapshot, `<prefix>/<collection>/snapshot-<lsn>.vidx` is uploaded with `aws s3 cp --checksum-algorithm CRC32C`.
- **The `aws` CLI runs as a child process** with an argument list, no shell. It brings multipart uploads, retries and role credentials. The alternatives: the AWS SDK for C++ is a very large build dependency, and `curl` can sign a request but doesn't do multipart uploads or find role credentials. The process call needs raw pointers, so it goes beside `src/persist/posix_file`.
- **Only the newest snapshot of a collection waits for upload.** If a newer one replaces it, or its file is deleted meanwhile, the newer one is uploaded. Failures are retried after 1 s, doubling up to 5 minutes. They are logged and counted, and never affect a request.
- **A copy holds the state at its snapshot,** not later writes. How much is lost with the disk depends on how often snapshots are taken.
- **Restoring is an explicit command:** `vindex-server restore <file> <name>` checks the file and creates the collection from it, including the empty log segment that ADR 0015 requires. Letting `open()` accept a missing segment instead would hide lost writes. It refuses a name that exists.

### Image
Debian slim, with the server and the AWS CLI v2, for x86_64 and arm64. It runs as an unprivileged user with `/data` as the volume, and listens on `0.0.0.0` inside the container. The instructions publish the port on localhost only.

## Consequences
- Easier:
  - handlers are plain functions that call `Collection` and wait;
  - every status code comes from one table;
  - the server can be tried with `curl`.
- Harder:
  - over 80 connections, clients wait, and clients that never close hold up others;
  - a security fix in cpp-httplib means changing the pin by hand;
  - the AWS CLI makes the image much larger;
  - parsing JSON is a visible part of a small search, so numbers over HTTP are reported apart from the library's.
- Not protected:
  - whoever can reach the port can hold threads with slow requests, without a token. The proxy has to handle this;
  - a client with the write token can fill the disk or the memory limit.
- Revisit if:
  - JSON takes a large part of search time in the M11b benchmark: accept vectors as raw bytes, or add gRPC;
  - more than about 100 connections are needed: the library's mode without a thread per connection, or option 2;
  - reads during a compaction or at higher load need a second machine: replication, which is a stretch goal.

## Interview angle
- **Q: Why one thread per connection, when asynchronous servers are the norm?**
  A: A search is pure computing, so the cores are the limit, not the waiting. With 64 clients, 80 mostly sleeping threads cost little, and the code stays simple enough to check with ThreadSanitizer. A separate limit keeps the number of running searches at the number of cores.
- **Q: A client gets no answer to an upsert. What should it do?**
  A: Send it again. An upsert replaces the point with the same id, so repeating it gives the same result unless another client changed that id in between. The error codes also say whether anything was written: a 503 with `compacting` means no, `writes_stopped` means unknown.
- **Q: What did you check before trusting the HTTP library?**
  A: Its advisories, its defaults in the source, and its behaviour in a small test. By default a second server could bind the same port and requests went unanswered, and encoded slashes were decoded before routing. So the server sets its own socket option, and checks names on the raw path.
