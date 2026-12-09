# M1: review notes

## Read these closely (you'll be asked about them)
1. **`src/data/brute_force.cpp`, `search_range` and the thread split.** A bounded max-heap ordered by (distance, id) makes results deterministic, so multi-threaded output is bit-identical to single-threaded. Workers own disjoint output rows, and exceptions come back through `exception_ptr` after the `jthread`s join.
2. **`src/data/vecs.cpp`, `load_vecs`.** Explicit little-endian decoding with `std::bit_cast`, no struct casts. Every row's dim header is checked. Truncation is reported after the full rows are validated, so a wrong-dim row gets the more precise error.
3. **`src/distance/scalar.cpp` and `tests/distance_property_test.cpp`.** Why 8 accumulators bound the error, and why dot/cosine tolerance has to be relative to Σ|aᵢbᵢ| (cancellation).
4. **`bench/verify_ground_truth.py`.** How we proved SIFT1M recall 0.99944 is ties in the ground truth, not a bug.

## Open questions
1. ~~ADR 0011~~: **accepted** 2026-12-09.
2. **Recall definition for M3.** Id-based recall penalises ties: SIFT1M brute force tops out at 0.99944. Keep id-based recall only, or also report distance-threshold recall (what ann-benchmarks uses), which counts tied neighbours as hits? Both libraries are scored against the same ground truth, so the comparison stays fair either way. **Decided 2026-12-09: record both** (`recall_at_k` id-based as the headline, plus `recall_at_k_tie_aware`), added to the results schema in M3.
3. **hnswlib is built with `-march=native`** (its `setup.py` default) while vindex is portable by design (no `-march=native`). **Decided 2026-12-09: report both** in M3 (as shipped, and rebuilt portable with `HNSWLIB_NO_NATIVE=1`). CI already learned why: a cached native hnswlib wheel crashed with SIGILL on a different runner CPU, so CI now builds it portable and uncached.
4. ~~CI unverified~~: green on PR #1, ARM runner and TEXMEX FTP both work.

## Not done / deferred
- C++ HDF5 reader: the `VINDEX_HDF5` switch exists, but turning it on fails configure with a clear message.
- The intermediate commits were not individually rebuilt. Their `CMakeLists.txt` files were derived mechanically from the tested one, and the distance-step version is byte-identical to the one that was built and tested.

## Reviewer findings (`reviewer` subagent) and how each was handled
| Severity | Finding | Outcome |
|---|---|---|
| Blocking | Docs and PROGRESS not committed | Committed in the final `docs:` commit |
| Should fix | `--k` wider than the ground truth failed only after minutes of passes | Checked up front; test `KWiderThanGroundTruthFailsUpFront` |
| Should fix | vindex timed QPS from a per-query loop; hnswlib from a batch call | Both now use batch QPS plus a separate per-query latency pass. The existing t1 SIFT1M file predates this and says so (`config.timing`) |
| Should fix | "memory-bandwidth bound" was stated without evidence | Reworded as two hypotheses (bandwidth vs. P/E cores); measuring it is under Later |
| Should fix | `aligned_alloc.cpp` had no `// SAFETY:` comment | Added |
| Nit | A missing checksum was silently pinned, even in CI | Strict under `CI=true` or `VINDEX_STRICT_CHECKSUMS=1` |
| Nit | Temp dir left behind on a failed `tar` | Cleanup trap |
| Nit | Python reader ignored 1–3 trailing bytes | Size % 4 check, plus a test |
| Nit | `--threads` had no upper bound | Capped at 1024, plus a test |
| Nit | Loader: "after row 0" with no rows; EIO reported as a format error | Says "after N complete rows"; a short read is now `IoError` |
| Nit, kept | Truncation is reported only after the full rows are validated | Deliberate: a wrong-dim row gets the more precise message. The cost is one read of the file, error path only |
