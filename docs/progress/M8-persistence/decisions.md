# M8: decisions

The human approved the five decisions in `docs/tasks/M8.md`, ADR 0007 and the M8a plan. Rows marked **(agent)** were decided during implementation and are the ones to review.

| Decision | Why | Alternative rejected |
|---|---|---|
| One file of our own with a CRC per section ([ADR 0007](../../adr/0007-on-disk-format.md)) | Checked, mappable, one atomic rename | A plain dump, SQLite, a directory with a manifest |
| `load()` checks the structure as well as the CRCs | A file with valid CRCs can still hold ids that a Release build would read out of bounds | Trusting the CRCs |
| Level draws and child counts are not stored | Both can be recomputed, so the file can't contradict itself | Storing them |
| The fuzz target recomputes the CRCs of each input | It reaches the structure checks with no "skip checks" switch in the library | A test-only flag in `load()` |
| **(agent)** `posix_file.*` holds both `AtomicFile` and the mapping code | Both need the same error and descriptor helpers | A separate `atomic_file.*`, as planned |
| **(agent)** The fuzz target has a custom mutator that writes values into the header and sections | Plain byte mutations rarely make a file that is wrong in only one place | libFuzzer's own mutations only |
| **(agent)** `F_FULLFSYNC` falls back to `fsync()` only for "not supported" errors | Any other error is a real write failure, and falling back could hide it (found in review) | Falling back on every error |
| **(agent)** A header whose capacity × dims overflows is a `FormatError` | It escaped as `InvalidArgument` (found in review) | Translating the exception in `Index::load` |
| **(agent)** Byte-flip and truncation tests use 15 vectors, not 40 | Flipping every byte of the larger file took up to 12 s under the sanitizers | Sampling the bytes |
| M8b: `save()` of an index with mapped rows compares their CRC with the opened file's | Otherwise a new file would carry a correct CRC over damaged rows | Saving without the check |
| M8b: the search is a template over the row source, not only `Matrix` | No virtual call, and heap searches keep the same instructions | A virtual row accessor |
| M8b: a NaN distance becomes +infinity only for unchecked mapped rows and in re-ranking | Heap searches pay nothing | Checking every distance |
| M8b: each start-up sample is its own process, and records its page faults | A second open in one process would find everything warm | Timing opens in a loop |
| **(agent)** `--open-index` rejects the flags that describe a build | The file fixes them, so accepting them would mislabel a result | Ignoring them |
| **(agent)** `save()` deletes a leftover `.tmp` and creates a new file, instead of emptying it | An index opened from that `.tmp` would lose its rows and crash. `main` has this bug since M8a, for int8 files (found in the M8b review) | Emptying it, as in M8a |
| **(agent)** The crash test adapts its kill delay until about half the saves finish | With a fixed delay, four CI jobs on PR #21 never saw both the old and the new index left behind; all files were intact | A longer fixed delay |
