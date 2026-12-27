# SPEC: Vector-Index — HNSW Vector Search Engine from Scratch in C++

Repo: `github.com/Shohruz7/Vector-Index` · C++20 library `vindex` at repo root (CMake) · Later subprojects: `server/`, `python/`

---

## 1. Pitch

A from-scratch implementation of HNSW (Hierarchical Navigable Small World graphs), the algorithm inside most vector databases. It grows into a small vector search **server** with a write-ahead log, snapshots to S3 and crash recovery. Features:
- SIMD distance kernels for x86 and ARM
- int8 quantization with exact re-ranking
- memory-mapped persistence
- concurrent inserts and searches
- deletes, filtered search
- Python bindings

It's benchmarked against hnswlib and FAISS on standard datasets, on both Intel and Graviton.

**What makes it impressive**
1. Almost no new grads have built the thing underneath every RAG system, and can show recall/QPS/memory curves against the reference implementations.
2. **Low-level systems work in C++:** cache-friendly memory layout, SIMD intrinsics with runtime dispatch, lock design for concurrent graph mutation, a crash-safe on-disk format, all proven clean under AddressSanitizer, UndefinedBehaviorSanitizer and ThreadSanitizer.
5. **Like-for-like comparison:** hnswlib and FAISS are C++, so the benchmark compares C++ against C++. A gap can't be blamed on the language, only on design choices you can explain.
3. **Database-style infrastructure:** WAL, snapshots, recovery tests that kill the process mid-write, a deterministic performance CI and a reproducible cloud benchmark harness.
4. **It's shown in an AI application:** a small RAG demo (embed documents → index → answer questions) uses it end to end.

---

## 2. Resume bullet this project must back up

> Implemented HNSW from scratch with SIMD distance kernels and int8 quantization, reaching **[0.95]** recall@10 at **[8K]** QPS on SIFT1M, within **[15%]** of hnswlib while using **[4×]** less memory

| Placeholder | Benchmark | Section |
|---|---|---|
| 0.95 recall@10 at 8K QPS | Recall/QPS sweep, SIFT1M, single thread | §12.1 |
| within 15% of hnswlib | Same sweep; QPS compared **at equal recall** | §12.1 |
| 4× less memory | Vector storage f32 vs. int8 (also report total index memory) | §12.3 |

**Optional second bullet (Tier 2, only once M8 + M11 are built and measured):**

> Added an mmap'd crash-safe file format and a vector server with a group-commit WAL and S3 snapshots; survived **[200]** randomized `SIGKILL` crash tests with zero lost acknowledged writes, cold-starting a 1M-vector index in **[X] ms**

**Honesty notes (keep them in the README):**
- int8 vectors are exactly 4× smaller than f32, but graph links add a fixed overhead, so the **total** index shrinks by less. Put whichever you can defend on the resume, and phrase it precisely ("4× smaller vector storage" vs. "N× smaller index").
- If you end up faster than hnswlib, say so and explain why; if slower, the "within X%" phrasing is the honest one.

---

## 3. Goals and non-goals

**Goals**
- Recall/QPS curves competitive with hnswlib at the same `M` / `ef_construction`
- Correctness first: every optimisation proven not to change recall
- Crash-safe persistence: no corrupt index after a kill at any point
- Usable from C++, Python, and over the network (server)
- Sanitizer-clean: every test runs under ASan + UBSan in CI, and concurrency tests under TSan

**Non-goals**
- Distributed sharding/replication, GPU, product quantization (stretch), full-text hybrid search, a query language

---

## 4. Algorithm specification (what the agent must implement exactly)

Reference: Malkov & Yashunin, "Efficient and robust approximate nearest neighbor search using Hierarchical Navigable Small World graphs" (2016/2018). Read Algorithms 1–5 before reviewing any PR.

**Parameters:** `M` (max links per node on layers > 0), `M0 = 2M` (layer 0), `ef_construction`, `ef_search`, `mL = 1/ln(M)`.

**Insert(q):**
1. `level = floor(-ln(U(0,1)) * mL)` (seeded RNG for reproducible builds).
2. From the entry point at the top level, greedy-descend (ef=1) to `level+1`.
3. For each layer from `min(level, top)` down to 0: `SEARCH-LAYER(q, ep, ef_construction)` → candidates; choose neighbours with the **heuristic** (Algorithm 4: keep a candidate only if it's closer to q than to any already-selected neighbour; optional `extendCandidates`, `keepPrunedConnections`); add bidirectional links; for each neighbour whose degree now exceeds `M_max` (or `M0`), shrink its list using the same heuristic.
4. If `level > top`, update the entry point (atomically).

**Reachability (deviation, ADR 0012):** layer 0 keeps a protected bidirectional spanning tree (each node's link to and from its parent is never pruned), so layer 0 stays strongly connected and no node can become unreachable.

**Search(q, k, ef):** greedy descend to layer 0, `SEARCH-LAYER(q, ep, max(ef, k))`, return the top k.

**SEARCH-LAYER:** a candidate min-heap plus a result max-heap bounded by `ef`. Stop when the closest candidate is farther than the farthest result. Use a **visited set with a generation counter** (a `std::vector<uint32_t>` stamped with a per-query epoch, reused per thread), not a `std::unordered_set`: it's a big constant-factor win and a good interview detail.

**Distance metrics:** L2 (squared, no sqrt), inner product (negated for "smaller is closer"), cosine (normalise on insert, then IP).

---

## 5. Architecture

```
               ┌──────────────── clients ─────────────────┐
     C++ API (lib)       Python (nanobind, NumPy)      HTTP/gRPC (server/)
               └──────────────────────┬───────────────────┘
                                      │
                     Index API (include/vindex/index.hpp)
                 add · add_batch · search · search_filtered · remove
                 save · load · open_mmap · stats · compacted
                                      │
 ┌──────────────┬─────────────────────┼────────────────────┬──────────────────┬─────────────────┐
 │ graph/       │ storage/            │ distance/          │ quant/           │ filter/         │
 │ levels,      │ aligned contiguous  │ scalar, AVX2,      │ int8 scalar      │ tag lists and   │
 │ neighbour    │ f32 / int8 slabs;   │ AVX-512, NEON;     │ quantizer,       │ bitmaps, exact  │
 │ lists, entry │ id ↔ label maps;    │ runtime dispatch   │ asymmetric dist, │ scan, planner   │
 │ point, locks │ tombstone bitset    │ (once, at init)    │ re-rank          │                 │
 └──────────────┴─────────────────────┴────────────────────┴──────────────────┴─────────────────┘
                                      │
                          persist/: file format, mmap, atomic write
                                      │
     server/: collections, WAL, snapshots (local + S3), recovery, metrics, auth token
```

---

## 6. Component design

### 6.1 Memory layout (`graph/`, `storage/`)
- **Vectors:** one contiguous slab per collection, row-major, each row padded to a 64-byte boundary (cache line and SIMD-friendly). Internal ids are dense `uint32_t`; a separate map holds external `uint64_t` labels and optional metadata.
- **Layer 0 links:** a flat array of fixed-capacity blocks `[count: uint32_t][M0 × uint32_t]` per node, so neighbour lists are contiguous and indexable by id with no pointer chasing. Upper layers are sparse (few nodes), stored per node in a `std::vector<std::vector<uint32_t>>` or an arena.
- **Compare in an ADR:** nested `std::vector`s everywhere vs. a flat layer 0. Measure QPS and memory; this is your first optimisation story.
- **Prefetch:** when scanning a node's neighbours, issue software prefetch for the next neighbour's vector (`__builtin_prefetch`, which maps to `prefetcht0` / `prfm`). Measure the effect.

### 6.2 Distance kernels (`src/distance/`, raw pointers and intrinsics allowed)
- Kernels: L2² and dot product for f32×f32 (M5), and int8×int8 (i32 accumulation) (M7, where they are first used; f32×int8 is deferred, ADR 0004).
- Implementations: scalar reference; x86 AVX2+FMA; AVX-512 (if available); aarch64 NEON. Each x86 kernel lives in its own translation unit compiled with its own target flags (`-mavx2 -mfma`, `-mavx512f`), so **the binary never assumes a CPU it may not run on** (no `-march=native`).
- **Runtime dispatch:** detect CPU features once (`__builtin_cpu_supports("avx2")` on x86; NEON is baseline on aarch64) and store function pointers in a function-local `static` (thread-safe initialisation in C++11+). A `VINDEX_FORCE_SCALAR` environment variable forces the scalar path for tests and ablations.
- Remainder handling for dims not divisible by lane width; alignment assumptions documented and asserted in debug builds.
- **Property tests:** every kernel equals scalar within a relative 1e-5 (f32) or exactly (int8) on random vectors of dims 1..=1024.
- Google Benchmark micro-benchmarks per kernel and dim (96, 100, 128, 384, 768, 1536).

### 6.3 Quantization (`quant/`)
- **Scalar int8 (ADR 0004):** one global scale trained on all stored vectors, mapping to [-127, 127]: the data's min..max for L2, the largest absolute value with no offset for inner product and cosine. `quantize(path)` converts a finished f32 index once; it is read-only afterwards.
- **Search modes:**
  - symmetric int8 distances for the graph traversal (asymmetric f32 query vs. int8 data is deferred, ADR 0004)
  - then **re-rank** the top `rerank_k` candidates with exact f32 distances, read from an mmap'd f32 file so it doesn't have to be resident
- Report recall loss vs. f32 at each `ef`, and how `rerank_k` recovers it.
- Stretch: product quantization (PQ) with ADC lookup tables.

### 6.4 Concurrency
- **Reads:** lock-free with respect to other reads. The vector slab is append-only (pre-allocated capacity, growth by chunked segments so existing pointers stay valid); `len` is a `std::atomic<uint32_t>` published with `memory_order_release` / `acquire` after a vector and its links are fully written.
- **Writes:** a striped lock table (`std::shared_mutex` or a spinlock per stripe; lock = `id % N_STRIPES`) guarding neighbour lists. Inserts lock one neighbour list at a time, never two simultaneously, which avoids deadlock (document the lock-ordering argument). The entry point is a `std::atomic<uint64_t>` packing (id, level), updated with `compare_exchange`.
- **Parallel build:** a small fixed thread pool (`std::jthread` workers pulling batches from an atomic counter), which is safe because of the above. Report the speedup curve.
- **Testing:**
  - a stress test (N writer threads + M reader threads + deletes for 10 minutes; recall stays within tolerance; no panics)
  - every concurrency test also runs under **ThreadSanitizer** (`make test-tsan`), which must report zero races
  - a focused test that hammers the publish/entry-point protocol on a tiny graph under TSan

### 6.5 Deletes and compaction
ADR 0005 has the rules.
- **Remove** marks a tombstone bit. Search traverses removed nodes (to keep the graph connected) but counts only live ones towards `ef`, and never returns removed ones. The label can be used again at once.
- **Compaction** rebuilds the live vectors into a new index, which the caller swaps in. The library reports the number of removed vectors; when to compact (default 20%) is the server's policy (M11). Measure recall before/after heavy deletes.

### 6.6 Filtered search (`filter/`)
- Metadata: a small typed key/value per vector (`uint64_t` tags, strings via an interned dictionary); per key/value pair the index keeps a list of ids, or a bitmap once that is smaller. A filter compiles to a bitmap of allowed ids. ADR 0006.
- **Two strategies:**
  - **Traversal:** only add allowed nodes to results, but still traverse disallowed nodes for connectivity.
  - **Scan:** compute the distance to every allowed id, exactly, with SIMD.
- **Planner:** with `m` allowed ids out of `n`, scan if `m² ≤ 12 · ef · n`. Otherwise traverse with a budget of `m` distances, and scan if it runs out. Post-filtering was dropped: it never needed fewer distances than the traversal.
- Benchmark both across selectivities (§12.5); the crossover plot is the deliverable.

### 6.7 On-disk format (`persist/`)
ADR 0007 has the exact bytes and rules. Version 1:
```
[Header 4 KiB]
  magic "VIDX" · format_version u32 · file size · dims · M · ef_construction · capacity · seed
  count (ids in use) · parent fallbacks · entry_point · metric u8 · encoding u8 (f32|i8)
  int8 scale and offset · section table (id, crc32c, offset, len) × N · header_crc32c
[Section: vectors]      64-byte aligned f32 rows (mmap-able directly)
[Section: quant codes]  int8 only
[Section: layer0 links] fixed-size blocks
[Section: upper layers] fixed-size blocks for nodes with level >= 1
[Section: levels]       u8 per internal id
[Section: parents]      u32 per internal id (ADR 0012)
[Section: labels]       u64 per internal id; UINT64_MAX marks an unused id
```
Version 2 (M9) adds a tombstone bitset (M9a) and tags (M9b).
- **Encoding:** all integers fixed-width little-endian, written field by field. Never `memcpy` a struct with padding to disk.
- **Atomic save:** write to `<path>.tmp`, sync the file (`F_FULLFSYNC` on macOS), `rename` over the target, then `fsync` the directory.
- **Load:** `load()` verifies magic, version, all CRCs and the graph's structure; it refuses partial or corrupt files with a precise error. A fuzz target (libFuzzer) feeds random bytes to the loader under ASan and must get past the CRCs.
- **mmap mode:** `open_mmap()` serves the f32 rows directly from the mapped file and reads the rest into memory. It checks everything except the f32 rows, and the index is read-only. Measure cold vs. warm start, including the first queries.
- **Version policy:** a newer reader reads older formats; a writer always writes the current format; a reader rejects newer versions and unknown sections.

### 6.8 Server mode (`server/`)
- **API:** HTTP/JSON with cpp-httplib; ADR 0016 has the request and answer formats, status codes and limits. gRPC (grpc++) is a stretch goal. Endpoints:
  - `PUT /collections/{name}` (dims, metric, M, ef_construction, capacity); f32 only, because a quantized index is read-only
  - `POST /collections/{name}/points` (upsert batch: id, vector, tags)
  - `POST /collections/{name}/search` (vector, k, ef, filter)
  - `DELETE /collections/{name}/points` (ids)
  - `POST /collections/{name}/snapshot`, `GET /collections/{name}/stats`
  - `GET /health`, `GET /metrics`
- **Durability** (ADR 0015 has the exact bytes and rules):
  - **WAL:** an append-only log with one record per upsert or delete request (length, LSN, type, payload, CRC-32C), in segment files. Group commit: requests that arrive while one group is written share the next sync; an optional wait makes groups larger. In `durable` mode the ack is returned after the sync and after the write is applied. In `fast` mode it doesn't wait for the sync, which runs at least every second (configurable): a killed process loses nothing, a power cut may.
  - **Snapshots:** `save` of the index file on request and after a set number of logged points (default 100,000). The two newest are kept, and the WAL back to the older one. Optional upload of each new snapshot to **S3** (multipart, with a checksum, through the `aws` CLI). `vindex-server restore <file> <name>` makes a collection from a copy.
  - **Recovery:** load the newest valid snapshot, then replay the WAL records after its LSN. A bad record at the very end is a torn write and is dropped; a bad record anywhere else makes the collection refuse to open.
- **Crash tests:** a harness spawns the server, drives writes, sends `SIGKILL` at random points (including mid-snapshot and mid-WAL-append), restarts, and verifies every acknowledged write is present (durable mode) and the index loads and passes recall checks. 200 iterations in a nightly CI job.
- **Auth:** static bearer tokens from env, one read-only and one read-write; both are required. No TLS: the server listens on localhost unless told otherwise, and needs a TLS proxy in front anywhere else.
- **Metrics:** `vindex_search_seconds` (histogram), `vindex_search_visited_nodes`, `vindex_upsert_total`, `vindex_wal_fsync_seconds`, `vindex_snapshot_seconds`, `vindex_points`, `vindex_tombstone_ratio`, `vindex_memory_bytes{kind}`.

### 6.9 Python bindings (`python/`)
- nanobind + scikit-build-core; `Index(dims, metric, M=16, ef_construction=200, quant=None)`, `.add(np.ndarray[float32], ids)`, `.search(queries, k, ef) -> (ids, distances)` (batch, **releases the GIL** with `nb::gil_scoped_release`, parallel over queries), `.save(path)`, `Index.load(path, mmap=True)`.
- Zero-copy input from contiguous float32 NumPy arrays; clear errors on wrong dtype or shape.
- Wheels built in CI for linux x86_64 and aarch64 and macOS arm64 (cibuildwheel), published as GitHub release artifacts (PyPI is optional).

---

## 7. Datasets

| Dataset | Dims | Metric | Size | Source |
|---|---|---|---|---|
| siftsmall | 128 | L2 | 10K base, 100 queries | TEXMEX corpus (tests) |
| SIFT1M | 128 | L2 | 1M base, 10K queries, GT | TEXMEX corpus / ann-benchmarks HDF5 |
| GloVe-100 | 100 | angular | ~1.18M | ann-benchmarks HDF5 |
| Recommended: an LLM-embedding set (e.g. a public 1M × 1536 OpenAI-embedding set such as the DBpedia entities set on Hugging Face) | 768–1536 | cosine | 1M | verify license; shows behaviour at the dims RAG systems actually use, where SIMD and int8 matter most |

`make data` downloads into `data/` with checksums and is idempotent. Ground truth is used as provided; for derived subsets it's computed with brute force and cached.

---

## 8. Infrastructure

### 8.1 Benchmark infrastructure (`infra/`, CDK TypeScript)
```
BenchBaseStack (kept; `make bench-base`, deployed once)
├─ S3 bucket: dataset cache (avoid re-downloading from origin) + results upload
└─ Budget: monthly, alerts at 50/80/100% through SNS to email

BenchStack (ephemeral; `make bench-up` / `make bench-down`)
├─ VPC: 1 public subnet, no NAT; S3 gateway endpoint
├─ EC2 c7i.2xlarge  (Intel Sapphire Rapids: AVX2 + AVX-512 path)
├─ EC2 c7g.2xlarge  (Graviton3: NEON path)
│    each terminates itself after uploading its results, or at a time cap
├─ SSM Run Command document: run-bench (commit, dataset, grid) → install the toolchain, clone at
│    the commit, fetch datasets from the S3 cache, sweep, results JSON to S3
└─ IAM: instance role limited to the bucket + SSM; tags project=Vector-Index env=bench
```
- Two stacks because they have different lifetimes: destroying the machines must not delete the dataset cache, the results or the budget (ADR 0014).
- A runner script (`bench/cloud.py`) starts `BenchStack`, runs the matrix on both instances via SSM, pulls the results JSON into `bench/results/`, and destroys the stack. One command, fully reproducible. The target is about $10 per full session on both machines (was $3; changed 2026-12-23 because the full grid takes hours per machine).
- **Host hygiene:** a dedicated instance type (no burstable t-class), CPU model and governor recorded, `taskset` pinning for single-thread runs, and an idle system otherwise. Disable turbo where possible, or report that it's on.

### 8.2 Server deployment (demo, optional)
- A single t4g.small running the server container, with an EBS gp3 volume for WAL and snapshots. Each snapshot is uploaded to S3 and expires there after 7 days.
- CDK `ServerStack`; SSM-only access, no inbound rule; it ends itself after 24 hours at the latest. No CloudWatch alarms: it lives for hours (ADR 0017).
- Speed is measured on `BenchStack`'s machines, not here (ADR 0017).

### 8.3 CI/CD
- `ci.yml` (PR): clang-format check, clang-tidy (warnings as errors), build with `-Wall -Wextra -Wpedantic -Werror`, tests under **ASan + UBSan** on **ubuntu x86 and ubuntu arm64 runners** (exercises both SIMD paths), a Release build + tests (catches optimiser-only bugs), recall regression on siftsmall (min recall@10 at fixed ef).
- `perf.yml` (PR): **deterministic performance gate** with Valgrind `callgrind` (instruction counts, not wall time, so CI noise doesn't matter) on search and insert over a fixed 10K dataset. Fails on a >5% instruction-count regression vs. the `main` baseline.
- `nightly.yml`: the 10-minute concurrency stress test under TSan, loader fuzzing (libFuzzer + ASan, 10 minutes), and 200-iteration crash-recovery tests for the server.
- `release.yml` (tag): Python wheels (cibuildwheel matrix), server image to GHCR/ECR (OIDC), GitHub release with checksums.

---

## 9. Observability (library + server)
- Library: per-search counters (visited nodes, distance computations, hops per layer) returned by a separate call, `search_with_stats()`. Plain `search()` is compiled without counting, so normal searches pay nothing, and nothing is stored on the index, so it stays correct under concurrent search. The benchmarks use it to explain *why* one config is faster. (Changed in M4 from a `VINDEX_STATS` build option.)
- Server: Prometheus metrics (§6.8), structured logs, a `/collections/{name}/stats` endpoint with memory breakdown, level histogram, average degree and tombstone ratio.

---

## 10. Security (server)
- Bearer tokens; request size limits; a limit on `k` and `ef` per request (prevents expensive queries); collection name validation (no path traversal into the data dir); a limit on the memory a new collection may reserve; snapshot paths are never user-controlled. Values in ADR 0016.

---

## 11. Reliability and failure modes (server)

| Failure | Behaviour | Recovery |
|---|---|---|
| Crash mid-WAL-append | torn tail record | detected by CRC on replay, dropped |
| Damaged WAL record before the end | valid records follow it | refuse to open the collection, name the file and offset |
| Crash mid-snapshot | `.tmp` file left behind | ignored on boot; previous snapshot + WAL used |
| Disk full | WAL append fails | cut the partial append off, reject writes with 507, keep serving reads, alarm; writes work again once there is space |
| WAL sync fails, or no memory to apply a logged write | the log and the disk or index may differ | reject writes until the collection is reopened, keep serving reads, alarm; never retry the sync |
| Corrupt index file | CRC mismatch on load | set it aside, fall back to the previous snapshot and the WAL after it, log loudly |
| S3 upload failure | snapshot kept locally | retry with backoff; metric + alarm |
| Memory pressure | — | mmap mode for vectors; int8 quantization; documented sizing formula |

---

## 12. Benchmarks

Fixed instances (§8.1), single-thread unless noted, warm cache, 3 runs, report the median. CPU model is in every results file.

### 12.1 Recall vs. QPS (produces "0.95 @ 8K QPS" and "within 15% of hnswlib")
- Build grid: `M ∈ {12, 16, 32}`, `ef_construction ∈ {100, 200, 400}`
- Sweep `ef_search ∈ {10, 16, 24, 32, 48, 64, 96, 128, 192, 256, 400}`; measure recall@10 and QPS for each
- Same grid for **hnswlib** and **FAISS (IndexHNSWFlat)**, same threads and same machine
- **How each side is driven (keep it fair):** this index runs through the `vindex-bench` C++ binary (`tools/vindex_bench.cpp`), which loads the dataset, builds, sweeps `ef` and writes JSON; hnswlib and FAISS run from the Python harness through their native batch search with threads pinned to 1. Both sides exclude load and build time from QPS, use the same query set in the same order, and are pinned to the same core. Per-query latency (p50/p99) is recorded on both sides as well as QPS. The Python harness merges both JSON files into one results file.
- Plot recall (x) vs. QPS (y, log) per library and Pareto frontiers. Headline: QPS at recall 0.95 (interpolated along each frontier) for your index vs. hnswlib
- Repeat on c7i (AVX2 / AVX-512) and c7g (NEON); report both

### 12.2 Build
- Build time single-thread and 2/4/8 threads; speedup curve; recall of parallel builds vs. single-thread builds (should match within noise)

### 12.3 Memory (produces "4×")
- RSS and file size for f32 vs. int8; vector bytes vs. link bytes broken down. An int8 file is larger than an f32 one, because it also holds the f32 rows for re-ranking: "4×" is about memory
- Start-up of a saved index: `load()` vs. `open_mmap()`, cold and warm page cache (`bench/startup.py`)
- Recall@10 at fixed ef: f32 vs. int8 (no re-rank) vs. int8 + re-rank (k_rerank ∈ {20, 50, 100})

### 12.4 Optimisation ablations (your best interview material)
- Flat layer-0 layout vs. nested `std::vector`s
- Visited set: generation-stamped array vs. `std::unordered_set` vs. bitset
- SIMD on/off per kernel; prefetch on/off
- Allocator (system vs. mimalloc) and `std::vector` growth vs. pre-reserved capacity
- Each row: QPS at fixed recall, and the explanation from `stats()` (distance computations per query, cache misses via `perf stat` on Linux)

### 12.5 Filtered search
- Random tag with selectivity 50%, 10%, 2%, 0.5%; recall and QPS for the traversal, the scan and the planner. Plot the crossovers.

### 12.6 Server (supporting)
- Upsert throughput in `durable` vs. `fast` WAL mode (group-commit window sweep)
- Search QPS and p99 over HTTP with 64 concurrent clients
- Recovery time vs. WAL length; cold start with mmap vs. full load

---

## 13. Testing strategy

| Layer | What | Tooling |
|---|---|---|
| Unit | heaps, level generation distribution, neighbour heuristic on hand-made 2-D point sets, file header encode/decode | GoogleTest |
| Property | SIMD == scalar; graph invariants after random insert/delete sequences: no self-loops, degree ≤ max, bidirectionality where expected, every live node reachable from the entry point | RapidCheck (GoogleTest integration) |
| Memory safety | the whole test suite under ASan + UBSan | CI, every PR |
| Recall regression | siftsmall: recall@10 ≥ threshold at fixed ef (CI) | GoogleTest |
| Concurrency | stress test under TSan | `make test-tsan`, nightly |
| Persistence | round-trip save/load equality; corruption tests (flip random bytes → load must fail cleanly); loader fuzzing | GoogleTest, libFuzzer |
| Crash recovery | SIGKILL harness against the server | nightly |
| Python | pytest on bindings: dtype/shape errors, results match the C++ API | pytest |
| Perf | callgrind instruction-count gate; Google Benchmark locally | CI |

---

## 14. Milestones

**Tiers.** The spec is deliberately bigger than what the resume bullet needs. Build in tier order and stop whenever the tier you're in is done.

| Tier | Milestones | Unlocks |
|---|---|---|
| **1: resume-ready (cut line)** | M1–M7 | Bullet A: recall/QPS vs. hnswlib (§12.1) and memory (§12.3) on a local machine |
| 2: database depth | M8, M11 | Optional bullet B: crash-safe format, WAL, recovery tests |
| 3: breadth and polish | M9, M10, M12, M13 | Filtered search, Python + RAG demo, cloud x86 vs. Graviton runs, polish |

Local-machine numbers are fine for Tier 1 as long as the CPU model is recorded. The cloud matrix (M12) adds the x86 vs. ARM comparison; it isn't needed for the headline.

| # | Milestone | Acceptance criteria |
|---|---|---|
| M1 | Loaders + brute force + recall harness | See `docs/tasks/M1.md` |
| M2 | Single-thread HNSW (scalar) | Insert/search per §4 with the flat layer 0 + generation visited set (ADR 0001) and guaranteed layer-0 reachability (ADR 0012); recall@10 ≥ 0.95 on siftsmall at some ef; graph invariants property test; simple layout/visited variants kept for ablation |
| M3 | Comparison harness | `vindex-bench` sweep mode; full §12.1 sweep vs. hnswlib + FAISS on SIFT1M (local machine is fine), Pareto plots, QPS at recall 0.95 interpolated |
| M4 | Layout + visited-set ablations, prefetch | §12.4 rows from the M2 variants (flat vs. nested; generation vs. unordered_set vs. bitset) plus prefetch on/off; recall unchanged |
| M5 | SIMD kernels | AVX2, AVX-512, NEON + dispatch; property tests vs. scalar; CI on both arches; callgrind gate |
| M6 | Concurrency | Parallel build, concurrent search during insert, stress tests clean under TSan |
| M7 | Quantization + re-rank | int8 kernels and modes; §12.3 results |
| M8 | Persistence | File format, atomic save, CRCs, mmap load, corruption tests, loader fuzz target |
| M9 | Deletes + filtered search | Tombstones, compaction, tag filters, adaptive planner. The §12.5 benchmark is deferred (2026-12-25) |
| M10 | Python bindings + wheels + RAG demo | nanobind + cibuildwheel matrix; NumPy API; harness can use the bindings; `examples/rag_demo.py` (embed a small document set with a local embedding model, index, answer questions) |
| M11 | Server + WAL + snapshots | HTTP API, WAL with group commit, snapshots (local + S3), recovery, crash harness |
| M12 | Cloud bench infra + final runs | CDK BenchStack, `bench/cloud.py`, full matrix on c7i + c7g, results committed |
| M13 | Polish | README with curves; ADRs; write-up |

---

## 15. ADRs to write
1. Memory layout for links (flat layer 0 vs. nested vectors)
2. SIMD strategy: raw intrinsics in per-target translation units + runtime dispatch vs. a portable SIMD library (Highway, xsimd) vs. `std::experimental::simd`
3. Concurrency model and lock ordering
4. Quantization approach and re-rank depth
5. Delete strategy (tombstones + repair vs. full rebuild)
6. Filtered search planner and thresholds
7. On-disk format and versioning policy
8. WAL durability modes, group commit, snapshots and recovery (written as ADR 0015)
9. Server protocol: HTTP/JSON first vs. gRPC (written as ADR 0016)
10. Benchmark methodology: why equal-recall comparison, why single-thread headline
11. C++ conventions: error handling (exceptions vs. `std::expected`-style results at API boundaries), ownership (no raw `new`/`delete`; RAII everywhere), and where raw pointers are allowed
12. Guaranteed layer-0 reachability (protected spanning tree vs. accepting orphans as hnswlib does)

---

## 16. Stretch goals
- Product quantization; DiskANN-style on-disk graph for datasets larger than RAM
- gRPC API; replication by WAL shipping to a follower
- Hybrid search (BM25 + vector) with reciprocal-rank fusion

---

## 17. Risks

| Risk | Mitigation |
|---|---|
| Subtle recall bugs hidden by "good enough" numbers | Always compare against hnswlib's curve at the same params; graph invariant tests |
| SIMD bugs on one architecture only | CI on x86 and ARM; property tests vs. scalar |
| Concurrency bugs that appear rarely | TSan on every concurrency test, nightly stress, keep the lock protocol simple and documented |
| Memory bugs (use-after-free, overflow) that only show up later | ASan + UBSan on every test run in CI; fuzz the loader; raw pointers only in two directories |
| Undefined behaviour the optimiser exploits | Release-mode test job in CI; UBSan; `-Werror` |
| Spending all the time on micro-optimisation | Milestones gate it; ship M10 (bindings) before deep tuning |
| Cloud bench costs | Ephemeral stack, one-command teardown, budget alarm |

---

## 18. Interview prep (answer out loud)
1. Explain HNSW from first principles on a whiteboard. Why layers? Why that level distribution?
2. What do `M`, `ef_construction` and `ef_search` trade off? Show it on your plots.
3. Why does the neighbour-selection heuristic beat "closest M"?
4. Why is your QPS higher or lower than hnswlib's? What did profiling show?
5. How do concurrent inserts and searches stay safe? What's the lock order and why can't it deadlock?
6. How does your WAL guarantee acknowledged writes survive `kill -9`? What's a torn write?
7. When does filtered search fall over, and what does your planner do about it?
8. Why re-rank after int8 search? How did you pick the depth?
9. IVF-PQ vs. HNSW vs. DiskANN: when would you use each?
10. How do you keep performance CI stable when wall-clock benchmarks are noisy?
11. How do you keep a C++ codebase memory-safe? What have ASan, UBSan and TSan caught for you?
12. How does runtime SIMD dispatch work, and why not just compile with `-march=native`?
