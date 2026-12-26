# M11a plan: durable collection (WAL, snapshots, recovery, crash harness)

Status: **approved 2026-12-26.** Task: [M11](M11.md), M11a without the mapped links. ADR 0015.

Follows ADR 0015, on branch `task/M11-server`. Mapped links come later and need their ADR 0007 amendment first. No HTTP, no new dependency.

## Files
- **`src/persist/posix_file.*` (changed):** `AppendFile` (write, sync, truncate), a directory lock with `flock`, directory sync, and `truncate` in `FileOps` so tests can make it fail.
- **`server/wal_format.*`:** encodes and decodes segment headers, records and payloads. Works on memory only, so it can be fuzzed.
- **`server/wal.*`:** appends a group, cuts back a failed append, changes segments, and reads a segment under the damage rule.
- **`server/collection.*`:** the writer thread, group commit, snapshots, recovery and compaction.
- **`server/errors.hpp`:** `CollectionFull`, `Unavailable` (compacting) and `WritesStopped`, all derived from `vindex::Error`.
- **Tests:** `tests/{wal_format,wal,collection,collection_model,collection_crash}_test.cpp`, `tests/crash_writer.cpp` (the child process), `fuzz/read_wal.cpp` and its seeds.
- **Build:** a `vindex_server_lib` target in CMake; `server/` in the `Makefile` sources and the clang-tidy header filter; `nightly.yml`.
- **Reused:** `crc32c`, `AtomicFile`, `get`/`put`, `detail::check_vector`, `Index::save`/`load`/`compacted`.

## Main interface
```cpp
struct Point { std::uint64_t id; std::vector<float> vector; std::vector<Tag> tags; };
struct CollectionOptions {
  Durability mode = Durability::durable;             // or fast
  std::chrono::milliseconds group_wait{0}, sync_interval{1000};
  std::size_t snapshot_points = 100'000;
  double compact_ratio = 0.2;
  std::size_t compact_threads = 1;
};
class Collection {                                   // calls are safe from any thread
  static Collection create(path dir, const IndexParams&, const CollectionOptions&, const FileOps& = posix_ops);
  static Collection open(path dir, const CollectionOptions&, const FileOps& = posix_ops);
  void upsert(std::vector<Point>);                   // returns once acknowledged, or throws
  void remove(std::vector<std::uint64_t> ids);
  std::vector<Neighbor> search(query, k, ef, const Filter& = {}) const;
  void snapshot();
  CollectionStats stats() const;
};
```

## Steps (each ends with `make lint && make test-fast` and a commit)
0. Commit the accepted ADR 0015, SPEC and task changes, plus this plan as `docs/tasks/M11a-plan.md`.
1. **Build setup and file calls.** Tests: short writes, full disk, failed truncate, a second lock on the same directory.
2. **WAL format and fuzz target.** Tests: round trips, every flipped byte, wrong lengths and counts, unknown types and versions.
3. **WAL segments.** Tests: cut the last record at every byte; damage in the middle refuses and names the offset; a failed append leaves no partial record.
4. **Collection: create, write, search, reopen by replay,** in both modes. Tests: sync comes before acknowledgement, also for a shared sync; a failed sync stops writes until reopened; writes work again once a full disk has space.
5. **Snapshots and full recovery.** Tests: damaged newest snapshot gives the same contents from the older one; a missing segment refuses; old files are deleted only after success; a failed snapshot deletes nothing.
6. **Compaction.** Tests: writes are rejected and searches continue; replay that needs more slots than the capacity; a full collection.
7. **Model test:** random upserts, deletes, snapshots, compactions and reopens against a map plus brute force.
8. **Crash harness.** The parent starts a child, reads "sent" and "acknowledged" lines from a pipe, kills it at a random moment, reopens and checks. Several client threads, so groups form. A short run in the normal tests, 200 in `nightly.yml`. The child can also report an acknowledgement before it calls `upsert`; the harness must then report lost writes.
9. **Final checks:** `make test`, `make test-tsan`, 10 minutes of WAL fuzzing, the `reviewer` subagent, then notes in `docs/progress/M11-server/`.

## Choices the ADR leaves open
- After a failed compaction, the next attempt waits one minute.
- Closing a collection finishes the waiting requests and syncs. It takes no snapshot.
- If one id appears twice in a batch, the last one wins.

## Risks, and when we find out
- **The kill rarely hits a snapshot or compaction.** The child uses tiny thresholds, and step 8 counts what was running at each kill. The test fails if a kind never occurs in the 200 runs.
- **`SIGKILL` can't show a missing sync.** Step 4 checks that order with injected file calls.
- **Deadlock or a lost wake-up in the writer thread.** Steps 4 to 6 also run under ThreadSanitizer, not only step 9.
- **Slow tests under sanitizers.** Small vectors and small collections; the long crash run is nightly only.
- **The existing file code changes in step 1.** The save and load tests must pass unchanged.
