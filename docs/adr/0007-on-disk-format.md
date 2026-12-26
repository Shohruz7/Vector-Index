# 0007. On-disk format and versioning

Status: accepted
Date: 2026-12-24 (accepted 2026-12-24)

## Context
An index exists only in memory today. Building SIFT1M took 196 s on the Mac (`docs/progress/M7-quantization/results.md`), so it has to be saved. This ADR fixes what the file holds, how a save survives a crash, what a load checks, and how the format may change.

Constraints:
- **No corrupt index after a kill at any point** (SPEC §3). M11's snapshots will rely on it.
- **Fast start** (SPEC §6.7): the f32 rows of SIFT1M are 512,000,000 of 658,062,492 bytes (`bench/results/vindex-hnsw-sift1m-M16-efc200-int8-20261224-d3c3772.json`), so they should be usable without reading them all first.
- **A file is untrusted input.** The graph code only asserts that ids and list lengths are in range. In a Release build, a bad file that got through would mean out-of-bounds memory access.
- **ADR 0012 must survive a reload:** the next insert prunes lists by looking at each node's parent.
- An int8 index needs its scale and offset, its codes, and the f32 rows for re-ranking (ADR 0004).
- One developer, no new dependency without a reason, and all supported machines are little-endian.

SPEC §6.7 sketches a format but leaves out the parents and the seed, and it asks both for "verify all CRCs" and for a start in milliseconds.

## Options
1. **Our own single file: header, section table, aligned sections, a CRC per section.**
   - Pros: rows can be mapped straight from the file; damage is located by section; one file can be replaced atomically with a rename; no dependency.
   - Cons: we write and fuzz the parser ourselves.
   - Cost to switch later: a new version, plus a reader for old files once there has been a release.
2. **A plain dump of the arrays,** which is what hnswlib 0.8.0 does (`saveIndex` in `hnswalg.h`).
   - Pros: the least code.
   - Cons: no checksum or version. hnswlib checks that the lengths add up, which catches a cut file, but changed bytes load and can then crash or give wrong answers. It also writes straight over the target, so a kill during a save loses the old file.
   - Cost to switch later: high, because old files can't be recognised.
3. **An existing container** (SQLite, FlatBuffers, Arrow).
   - Pros: parsing, and in some cases transactions, are already solved and tested.
   - Cons: a large dependency for a few arrays. The graph checks below are still ours to write. SQLite splits large values across pages, so rows couldn't be mapped.
   - Cost to switch later: moderate.
4. **A directory with one file per array and a manifest.**
   - Pros: simple files; unchanged parts needn't be rewritten.
   - Cons: replacing several files at once needs a manifest protocol and cleanup of old files; harder to copy or upload as a unit.
   - Cost to switch later: moderate.

## Decision
**Option 1**, accepted by the human on 2026-12-24. A rename makes one file atomic with no extra protocol, and aligned rows give the mapped start. The scope decisions behind it are in [`tasks/M8.md`](../tasks/M8.md).

### File layout, version 1
All values are little-endian. Every section starts at a multiple of 64 bytes, in the order below, with zero bytes between sections. The file ends where the last section ends.

**Header (4,096 bytes; unused bytes are zero)**

| Offset | Type | Field |
|---|---|---|
| 0 | 4 bytes | magic `VIDX` |
| 4 | u32 | format version, 1 |
| 8 | u64 | file size |
| 16 | u64 | dims |
| 24 | u64 | M (M0 is always 2M) |
| 32 | u64 | ef_construction |
| 40 | u64 | capacity |
| 48 | u64 | seed |
| 56 | u64 | count: ids in use, gaps included |
| 64 | u64 | parent fallbacks (`IndexStats`) |
| 72 | u32 | entry point; `0xFFFFFFFF` if the index is empty |
| 76 | u8 | metric: 0 l2, 1 inner product, 2 cosine |
| 77 | u8 | encoding: 0 f32, 1 int8 |
| 78 | u16 | zero |
| 80 | f32 | int8 scale; 0 for f32 |
| 84 | u32 | number of sections |
| 88 | f64 | int8 offset; 0 for f32 |
| 96 | 24 bytes each | section table: id u32, CRC-32C u32, offset u64, length u64 |
| 4092 | u32 | CRC-32C of bytes 0 to 4091 |

**Sections**

| Id | Content | Length in bytes |
|---|---|---|
| 1 | f32 rows, padded to 64 bytes as in memory, normalised for cosine | count × padded row |
| 2 | int8 codes, padded to 64 bytes (int8 only; otherwise absent) | count × padded row |
| 3 | layer 0: per id, a u32 link count and 2M u32 slots | count × (1 + 2M) × 4 |
| 4 | upper layers: for each id with level ≥ 1, in id order, one block per layer from 1 up, each a u32 link count and M u32 slots | sum of levels × (1 + M) × 4 |
| 5 | level per id, u8 | count |
| 6 | parent per id, u32; `0xFFFFFFFF` for the root and for gaps | count × 4 |
| 7 | label per id, u64; `UINT64_MAX` marks a gap | count × 8 |

- **Unused link slots and row padding are written as zero,** so saving the same index twice gives identical bytes. The loader checks the slots; padding inside rows is covered only by the CRC, because nothing reads it.
- **Gaps:** an insert that failed beside others leaves an unlinked id. `UINT64_MAX` is free to mark it, because `add()` already rejects that label. A gap has level 0, no links and no parent.
- **Child counts are not stored.** They are recomputed from the parents, so they can't disagree with them.
- **The number of level draws is not stored.** The loader advances the level generator by `count`. Adding after a load then matches an uninterrupted build unless an earlier insert ran out of memory and gave its id back. A stored number would have to be limited anyway, since a damaged one could make the loader spin for years.

### Saving
1. Take the writer gate, so writers wait and searches continue.
2. Write everything to `<path>.tmp`, replacing any leftover from a crash.
3. Sync the file. On macOS use `F_FULLFSYNC`, because `fsync` there doesn't flush the drive's own cache.
4. Rename it over `<path>`.
5. Sync the directory, so the rename itself survives a power cut.

If a step up to the rename fails, `save()` removes the `.tmp`, throws `IoError` and leaves the old file unchanged. If step 5 fails, it also throws, but the new file is already in place. A process that still maps the old file keeps working, because the rename doesn't touch the old data. Two saves to one path at the same time are not supported.

### Loading
Checks run in this order, and a failure throws `FormatError` naming the path and the section:
1. Magic, then version, then the header CRC. Every future version keeps the first two in place, so an old reader can say "newer version" instead of "damaged".
2. Header values: the limits the `Index` constructor applies, count ≤ capacity, known metric and encoding. For int8 also count ≥ 1, dims ≤ 33,286, a finite scale above 0 and a finite offset.
3. Section table: exactly the ids, offsets and lengths that follow from the header and the levels, computed without overflow, and a matching file size. This comes before any large allocation for rows.
4. The CRC of each section, and zero bytes between sections.
5. Structure, because a correct CRC only proves the file is what some program wrote:
   - link counts are within the limit; unused slots are zero;
   - each neighbour id is in use, is not a gap, is not the node itself, and appears once in its list. **Duplicates matter:** a repeated protected neighbour could make pruning write past the end of a list;
   - an upper-layer neighbour exists on that layer;
   - the entry point has the highest level;
   - there is exactly one root, every other node reaches it through its parents, both directions of each parent edge are in layer 0, and no node has more than M children (ADR 0012);
   - labels are unique, apart from the gap marker;
   - no code is -128, because the integer distance limit in ADR 0004 assumes -127 to 127;
   - f32 rows pass the same check as `add()`: finite, and not too large.

| | `load()` | `open_mmap()` |
|---|---|---|
| f32 rows, f32 index | copied to memory | mapped |
| f32 rows, int8 index | mapped | mapped |
| Links, levels, parents, labels, codes | copied to memory | copied to memory |
| Checks | all | all except the CRC and values of the f32 rows |
| Accepts inserts | f32 yes, int8 no | no |

Since `open_mmap()` doesn't check the f32 rows, a search on it treats a NaN distance as +infinity. Damaged rows can then give wrong neighbours but no undefined behaviour.

Saving an index whose f32 rows are mapped from an index file compares their CRC with the one in that file, and throws `FormatError` if they differ. Otherwise the new file would carry a correct CRC over damaged rows. (Added with M8b.)

### Versions
- One version number for the whole file. Version 1 is frozen when M8a merges; any later change to the bytes or their meaning gets a new number.
- A writer always writes the newest version. A reader reads every version up to its own. Dropping an old one needs a new ADR.
- A newer version or an unknown section is an error. A reader that skipped a tombstone section would return deleted vectors. M9 adds tombstones and metadata as version 2.
- Each version has a small file committed as a test fixture, loaded by CI on x86 and ARM.

## Consequences
- Easier:
  - a kill during a save leaves the old or the new file, never a mix;
  - a file that passes `load()` meets the same graph guarantees as a freshly built index, so inserts can continue;
  - M11 snapshots are one file to rename and upload, and its WAL can reuse the CRC-32C code;
  - links could be mapped later without a new version.
- Harder:
  - every save rewrites the whole file and needs free disk space for a second copy; writers wait meanwhile;
  - an int8 file is larger than an f32 one (about 791 MB against 663 MB for SIFT1M, calculated), because it holds both;
  - any new state in the graph needs a new version, a fixture and loader checks;
  - checking the structure costs load time. M8b measures the total.
- Not protected:
  - a disk read error on a mapped row, or another program truncating the file, kills the process (`SIGBUS`);
  - a CRC detects damage, not tampering. A crafted file can be loaded without memory errors, but its answers mean nothing.
- Revisit if:
  - opening is too slow because of the 151 MB that is still read for SIFT1M (calculated): map the links;
  - M11 needs a fast start for collections that accept writes: add heap rows after the mapped ones;
  - full rewrites are too slow for M11's snapshots: consider option 4 or incremental files.

## Interview angle
- **Q: What happens if the process is killed in the middle of a save?**
  A: The save writes to a temporary file, syncs it, and only then renames it over the old one. A rename is atomic, so a reader sees the old file or the new one, never part of each. Syncing the directory afterwards makes the rename itself survive a power cut.
- **Q: You have checksums. Why check the graph structure too?**
  A: A checksum proves the bytes haven't changed since they were written, not that they make sense. A file with a neighbour id past the end and a correct checksum would make search read out of bounds. So the loader checks everything the search and insert code takes for granted, and a fuzzer attacks those checks past the checksums.
- **Q: How can an index open quickly if you verify everything?**
  A: It can't, so there are two calls. `load()` reads and checks the whole file. `open_mmap()` checks everything except the f32 rows, which are most of the file, and maps those; damaged rows can then cost accuracy but not memory safety.

## Amendment 1 (M9, 2026-12-25): version 2
Version 2 is version 1 with two more sections after the labels, always present:

| Id | Content | Length in bytes |
|---|---|---|
| 8 | tombstones: bit `id % 64` of the u64 at index `id / 64` is set if the vector was removed (ADR 0005) | ⌈count / 64⌉ × 8 |
| 9 | tags (ADR 0006), described below | what they need |

- **Extra checks:** a tombstone is only on an id in use and not a gap, and bits past the last id are zero. Labels must be unique among vectors that are not removed; a removed one keeps its old label, which may be in use again.
- **`open_mmap()`** reads and checks both sections like the others.
- **Version 1 files still load,** as an index without removals or tags. The writer always writes version 2.
- **Version 2 is frozen when M9b merges,** not M9a: M9b adds the tags to it. This is an exception to the rule above. There has been no release, so no version 2 file from in between needs to stay readable. Tags are stored as plain sorted id lists, not in CRoaring's own format, so that the loader can check them like everything else.

**The tags section** has no alignment inside it. It starts with the number of different tags (u64). Then, for each tag:

| Field | Type |
|---|---|
| key | u64 length, then that many bytes |
| kind | u8: 0 for a number, 1 for a string |
| value | u64, or a u64 length and that many bytes |
| number of ids | u64 |
| ids | u32 each |

- Tags are in strictly ascending order: by key, then numbers before strings, then by value. Strings compare byte by byte. A tag's ids are strictly ascending, so an index always gives the same bytes.
- The loader rejects a length that goes past the section, an unknown kind, tags or ids out of order or repeated, an id that is a gap or not in use, a tag without ids, and bytes left over. It checks each length before it allocates.
- A removed vector keeps its tags in the file, as in memory, until `compacted()`.

## Amendment 2 (M11a, 2026-12-26): faster checks, links stay checked
Status: accepted (2026-12-26)

### Why
`open_mmap()` reads and checks everything except the f32 rows. For SIFT1M most of that is the layer-0 links: 132,000,000 bytes (calculated: 1M × 33 × 4). A cold f32 open took 0.468 s and a **warm** one 0.320 s (`bench/results/startup-sift1m-20261225-1ebbf82.json`, Mac, indicative). So most of the time is computing, not reading.

A profile of a warm open (throwaway, 1M small vectors, not in `bench/results/`) shows where it goes: mostly `check_links()`. It copies and sorts every list to find repeated ids, and copies lists again to check the parent edges. The checksums come second.

The server opens its snapshots with `load()`, because a mapped index is read-only. Mapping the links would not speed up its recovery.

### Options
1. **Keep every check, and make them faster.**
   - Pros: no promise changes; helps `load()`, and so the server's recovery, as well as `open_mmap()`; a small change inside `src/persist/`.
   - Cons: a cold open still reads the links; the hardware checksum needs a kernel per architecture.
   - Cost to switch later: none, option 2 can follow.
2. **Map the links and check each count and id when a search uses it.**
   - Pros: the fastest open.
   - Cons: damage gives wrong neighbours and no error; more search variants; the first searches read links from disk; no help for `load()`.
   - Cost to switch later: low, the file doesn't change.
3. **Map them, with a checksum per block,** checked on first use.
   - Pros: damage is reported.
   - Cons: a new file version, searches that can fail, and the comparisons of option 2 are still needed.
   - Cost to switch later: a file version.

### Decision
**Option 1.** It replaces decision 10 in [`tasks/M11.md`](../tasks/M11.md), which chose option 2 before anyone had profiled an open.

- Repeated ids are found with one array that holds, for each id, the last list it was seen in. No copy and no sort.
- The parent edges are checked by reading the lists where they are.
- `crc32c()` uses the CPU's CRC-32C instructions (SSE4.2, ARMv8 CRC) if it has them, chosen at runtime, and today's tables if not. The results are identical, so files don't change.
- What is accepted and refused stays exactly the same. The existing corruption tests and the loader's fuzz target must pass unchanged, and a property test compares each CRC kernel with the tables.

### Consequences
- Easier: faster `load()`, `open_mmap()`, `save()` and server recovery, with no weaker promise.
- Harder: two more kernels to test. The check needs 4 bytes per vector while a file is opened.
- The first result still waits for a full read of the links when the file isn't cached.
- Revisit if the new SIFT1M start-up run is still too slow for a real use of a read-only index: then option 2. Its rules would be: a count above 2M is treated as 2M, an id past the end is skipped, each value is read once, and files with unused ids fall back to the full check.

### Interview angle
- **Q: Why not just map the links? That is what mmap is for.**
  A: The profile said that the time went into how we checked them, not into reading them. Fixing that kept every guarantee, and it also helped the server, which can't use a mapped index.
- **Q: How do you find a repeated id without sorting?**
  A: One array over all ids stores the number of the last list that contained each id. If an id already has the current list's number, it is repeated. The array never has to be cleared between lists.
