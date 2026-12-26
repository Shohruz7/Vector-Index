# 0015. WAL durability, group commit, snapshots and recovery

Status: accepted
Date: 2026-12-26 (accepted 2026-12-26)

## Context
`Index` can save itself safely (ADR 0007), but every write since the last save is lost when the process ends. M11a adds a `Collection` that loses no acknowledged write. This ADR fixes the log format, when a write is acknowledged, how snapshots and the log fit together, and what recovery accepts.

Constraints:
- **Saving per request is too slow.** An f32 SIFT1M file is 661,559,104 bytes and took 0.42 s to write (`docs/progress/M8-persistence/results.md`, Mac, indicative).
- **Replay is as slow as inserting:** about 5,100 vectors per second (calculated from the 196 s SIFT1M build in `docs/progress/M7-quantization/results.md`, Mac, indicative). Only recent snapshots keep recovery short.
- **An upsert is `remove()` and then `add()`,** and uses a new slot (ADR 0005). Capacity is fixed.
- **`save()` and `compacted()` block writers,** not searches (ADR 0003).
- **After a failed fsync, a retry can succeed although the data is lost,** because Linux may mark the unwritten pages as clean.
- **`SIGKILL` doesn't test fsync.** The kernel keeps data that was written but not synced. We test kills; surviving a power cut is a design goal, not a tested claim.
- One developer, no new dependency without a reason.

The decisions approved in [`tasks/M11.md`](../tasks/M11.md) are the starting point. Points this ADR adds to them are marked **(new)**.

## Options
1. **Our own log of requests, plus full snapshots with `Index::save`.** Each upsert or delete request is one record. Recovery loads a snapshot and repeats the requests after it.
   - Pros: small records; reuses `crc32c`, `AtomicFile` and `load()`; no dependency.
   - Cons: we write, fuzz and crash-test the log ourselves; replay costs a full insert per vector.
   - Cost to switch later: low. The log sits behind `Collection`, and a snapshot is enough to migrate.
2. **A log of changed bytes** (vector rows and link lists), as many databases do.
   - Pros: replay only copies bytes, with no distance computations.
   - Cons: one insert changes many neighbour lists, so records are larger. The log would depend on the memory layout, and the insert path would have to report every change.
   - Cost to switch later: high, because it reaches into the graph code.
3. **An embedded database (SQLite or RocksDB) for vectors and tags,** with the index as a derived copy.
   - Pros: tested durability and group commit; the index could be rebuilt with other parameters.
   - Cons: a large dependency and a second copy of every vector on disk. Tying a saved index to a position in the database, and replaying from there, is still ours to write.
   - Cost to switch later: moderate, a data migration.

## Decision
**Option 1.** The file and checksum code already exists, and a log of requests keeps durability out of the graph code. The slow replay is limited by taking snapshots often.

### One writer thread per collection
It repeats this loop, so nothing else ever changes the index or the files:
1. Take every waiting request as one group, up to 1,024 requests or 16 MiB (a larger single request is a group by itself).
2. Validate each request completely, including free capacity after the requests before it. Reject the bad ones.
3. Append the group to the log.
4. Sync the log.
5. Apply the records in order. Acknowledge each request once it is applied.
6. Take a snapshot or compact, if due.

**(new)** Syncing and applying don't overlap. Overlapping them would hide the sync time, but inserting is expected to be the larger part, and one loop is much easier to prove correct.

**Validation must catch everything `add()` can reject.** After step 3, the only failure left is running out of memory.

### Durability modes

| | `durable` (default) | `fast` |
|---|---|---|
| Acknowledged after | write, sync, apply | write, apply |
| Killed process | loses nothing acknowledged | loses nothing acknowledged |
| Power cut or kernel crash | should lose nothing acknowledged | may lose writes since the last completed sync |
| Setting **(new)** | `group_wait`: how long to wait for more requests before the sync; default 0 | `sync_interval`: longest time between syncs; default 1 s |

- **Group commit needs no timer.** Requests that arrive while one group is synced and applied form the next. With `group_wait` 0, a lone client never waits for others. M11b measures whether waiting helps.
- In `fast` mode the writer thread also wakes up to sync when no new request arrives.
- In `durable` mode, searches never see a write that a crash could undo. In `fast` mode they can.

### Files
One directory per collection:

| File | Content |
|---|---|
| `snapshot-<lsn>.vidx` | the index after all records up to `<lsn>` |
| `wal-<lsn>.log` | a log segment; `<lsn>` is its first record's |
| `LOCK` | held with `flock` while the collection is open, so a second process can't write to it **(new)** |

- LSNs count requests: 1, 2, 3, … with no gaps. In file names they have 20 digits.
- **Rule: for every snapshot N we keep, the segment starting at N + 1 exists.** Recovery refuses to open if it is missing.
- **Creating a collection** writes `wal-1`, syncs the parent directory, then writes `snapshot-0` (an empty index, which stores the parameters). The snapshot completes the creation. A directory with no snapshot and no records is an unfinished creation, and can be created again.

### Log format, version 1
All values are little-endian, encoded field by field (ADR 0011).

**Segment header (24 bytes):** magic `VWAL`, version u32, first LSN u64, zero u32, CRC-32C of the 20 bytes before it. A segment is created with `AtomicFile`, so its header is never half written.

**Record:** a 24-byte header, then the payload.

| Offset | Type | Field |
|---|---|---|
| 0 | u32 | payload length |
| 4 | u8 | type: 1 upsert, 2 delete |
| 5 | 3 bytes | zero |
| 8 | u64 | LSN |
| 16 | u32 | CRC-32C of the payload |
| 20 | u32 | CRC-32C of bytes 0 to 19 |

- **The header has its own CRC (new),** so a damaged length is never trusted.
- **Upsert payload:** number of points u32, dims u32, then per point: id u64, dims × f32 as the client sent them, number of tags u32, and the tags encoded as in ADR 0007 (key, kind, value).
- **Delete payload:** number of ids u32, then the ids as u64.
- One request is one record, so after a crash a batch is there completely or not at all. A running search can still see part of a batch.
- The version rules are ADR 0007's: a newer version or an unknown type is an error.

### Snapshots
**When:** on request, and after 100,000 logged points (a setting) **(new)**. That is about 20 s of replay at the rate above. SPEC says "periodic", but replay time depends on the number of writes, not on the clock. With nothing new in the log, no snapshot is taken.

**Steps**, on the writer thread, so new writes wait and searches continue:
1. Sync the log. Otherwise, in `fast` mode, a power cut could leave a snapshot that is ahead of the log and a gap between the two.
2. Start the segment N + 1, where N is the last applied LSN.
3. `save()` to `snapshot-<N>.vidx`.
4. Keep this snapshot and the one before it. Delete older snapshots, then the segments that end at or before the older kept one.

If a step fails, nothing is deleted, the collection goes on with the log it has, and the failure is reported.

**The log reaches back to the older snapshot,** not the newest. SPEC §6.8 truncates to the newest, which would make §11's fallback lose every write between the two.

### Recovery
1. Take the lock. Ignore `.tmp` files, and delete ours once step 4 has succeeded: their names are rarely used again, and a snapshot is large.
2. Load the newest snapshot. If that throws `FormatError`, log it, rename the file to `<name>.damaged`, and try the older one. The rename matters **(new)**: otherwise the damaged file would count as one of the two we keep, and the good one would be deleted. Any other error stops the opening, because a lack of memory doesn't mean the file is bad.
3. Read the segments after that snapshot and check them: headers, both CRCs, consecutive LSNs, payload contents.
4. Apply the records in order. If the free slots don't suffice, compact and go on. This always makes enough room, because each write fitted beside the live vectors when it was accepted.
5. **Rewrite the last segment (new)** with its valid records, through `AtomicFile`, before accepting writes or answering searches. This cuts off a torn tail. It also covers a failed sync: records can then be readable from memory although they never reached the disk, and syncing the old file again might not write them.

If step 5 fails, for example on a full disk, the collection opens for searches only.

**Damaged records**

| Found | Meaning | Action |
|---|---|---|
| Bad record in the last segment, no valid record after it | a write cut short by the crash | drop it, log its offset and size |
| Bad record in the last segment, a valid one with a later LSN after it | damage | refuse to open; name the file and offset |
| Bad record, wrong LSN or missing segment anywhere else | damage | refuse to open; name the file and offset |

After a bad header the next record's position is unknown, so recovery looks for a valid one at every later offset. A client could hide bytes that look like a record inside a tag. The worst result is a refusal, never a lost write.

### Failures while running

| Failure | Behaviour |
|---|---|
| Append fails (disk full) | cut the segment back to where the group began, **sync**, then reject the whole group. Without the sync, a rejected write could return after a power cut. Later writes are tried normally |
| Cutting back or its sync fails | stop writes |
| Sync fails | stop writes; never retry |
| Out of memory while applying | stop writes; the record is in the log, and reopening applies it |
| Compaction fails | keep the old index and go on; don't retry on every write |

**"Stop writes"** means that searches continue and every write is rejected until the collection is reopened. Requests that were in progress get an error saying the outcome is unknown: they may be there after reopening. Repeating an upsert or a delete is harmless unless another client changed the same id in between.

### Compaction
- It starts at 20% removed vectors (`removed / (size + removed)`, a setting), or when an upsert needs slots that removed vectors hold.
- Until the new index is swapped in, new writes are rejected as temporarily unavailable (503 in M11b). Searches use the old index, which is freed when the last of them ends.
- It isn't logged and takes no snapshot, because it doesn't change the contents.
- An upsert is rejected as "full" if its points don't fit beside the live vectors. **So a collection filled to capacity can't replace a vector** without a delete first.

## Consequences
- Easier:
  - one thread owns all changes, so the order of log, index and snapshot needs no locks to argue about;
  - replay uses the same code as a normal write;
  - backing up a collection is copying one snapshot file.
- Harder:
  - writes wait during a snapshot, and are rejected during a compaction, which is a full rebuild;
  - disk space: two snapshots, a third while saving, and the log back to the older one;
  - each opening rewrites up to one segment;
  - falling back to the older snapshot replays up to two intervals, about 40 s at the rate above;
  - a search between the two halves of an upsert finds neither version of the vector.
- Not protected:
  - **Damage to the very last record looks like a torn write,** so it is dropped even if it was acknowledged. The log message is the only trace.
  - **After a power cut, recovery may refuse although nothing acknowledged is lost.** A disk can store the later part of an unsynced group and not the earlier part. We prefer a refusal to a silent loss.
  - Both snapshots damaged, or the disk lost: restore from a copy (S3 in M11b).
- Tests this relies on: the order "sync, then acknowledge" is checked with injected file operations, because no `SIGKILL` test can see it.
- Revisit if:
  - sync time turns out to limit writes: overlap syncing and applying;
  - the pause for snapshots or compaction is too long: accept writes meanwhile and replay them into the new index;
  - replay is too slow: insert with several threads, or option 2;
  - recovery refuses after real power cuts: store in each record the last LSN known to be synced, which tells an unsynced tail from damage.

## Interview angle
- **Q: How does the log guarantee that an acknowledged write survives `kill -9`?**
  A: The request is written to the log before it is applied or acknowledged, and recovery repeats everything after the last snapshot. For `kill -9` the write call alone is enough, because the kernel still holds the data. The sync before the acknowledgement is for power cuts, so it needs its own test with injected file operations.
- **Q: What is a torn write, and how do you tell it from corruption?**
  A: It is a record that was only partly written when the process or machine stopped. It can only be at the end of the log, so a bad record with nothing valid after it is dropped. If valid records follow, dropping it would delete acknowledged writes, so the collection refuses to open and names the offset.
- **Q: Why not just retry a failed fsync?**
  A: On Linux a failed fsync can mark the unwritten pages as clean, so the next one reports success without writing them. We stop accepting writes instead. When the collection is reopened, recovery copies the valid records to a new file and syncs that, so nothing depends on the old pages.
