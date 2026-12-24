# 0013. Python bindings and packaging

Status: accepted
Date: 2026-12-23 (accepted 2026-12-23)

## Context
M10 puts the C++ index behind NumPy (SPEC §6.9). nanobind and scikit-build-core are already chosen there. Four choices are open: how a batch add works, what input is accepted, how raw NumPy memory enters the library, and how wheels are built.

Constraints:
- **The C++ API has gaps.** `add_batch` picks its own labels and needs a padded `Matrix`, so using it means copying the input. Batch search runs on one thread. Single `add` and `search` calls are safe from any number of threads (ADR 0003).
- **M7 is active in parallel** and is likely to change `src/index_core.hpp`.
- **Memory:** SIFT1M is 1M × 128 floats, 512 MB. A hidden copy doubles that, on top of the index's own copy.
- **Raw pointers** are allowed only in `src/distance/` and `src/persist/`, but NumPy hands over a pointer.
- Wheels for three platforms, one developer. `bench/` already requires Python 3.12.

## Options

### A. Batch add with caller-chosen ids
1. **The bindings call `Index::add` per row, from several threads.**
   - Pros: no copy of the input; no change to the C++ library or to M7's files; ids work as they are.
   - Cons: not all-or-nothing. Rows added before a bad row stay. The bindings need a small worker loop like the one in `add_batch`.
   - Cost to switch later: low. The Python signature stays the same.
2. **A new C++ `add_batch(vectors, labels, threads)`.**
   - Pros: every row is checked before the first insert, and C++ callers get it too.
   - Cons: copies the input into a `Matrix`, or needs a new view type in the public API; conflicts with M7.
   - Cost to switch later: moderate, since it is public C++ API.
3. **Existing `add_batch` plus an id table in Python.**
   - Pros: no C++ change.
   - Cons: copies the input, and keeps a second label map that must stay correct through failures, M8's files and M9's deletes.
   - Cost to switch later: high, once saved indexes depend on it.

### B. Input that isn't C-contiguous float32
1. **Reject it with a `TypeError` that names the fix.**
   - Pros: no hidden copy; the cost is visible in the caller's code.
   - Cons: float64, NumPy's default, needs an explicit `np.ascontiguousarray(x, dtype=np.float32)`.
   - Cost to switch later: low. Accepting more input breaks nobody.
2. **Convert with a copy.** This is nanobind's default for typed array arguments.
   - Pros: convenient.
   - Cons: silently doubles memory and rounds float64.
   - Cost to switch later: high. Rejecting input that used to work breaks callers.

### C. Wheels
1. **One stable-ABI wheel per platform, Python 3.12+** (`STABLE_ABI`, `wheel.py-api = "cp312"`).
   - Pros: 3 wheels, which also cover later Python versions.
   - Cons: nanobind's docs say the stable ABI is slower per call. We haven't measured it.
   - Cost to switch later: low, a build setting.
2. **One wheel per Python version.**
   - Pros: the fastest calls.
   - Cons: 3 more wheels to build and test for every Python version, and a new release for each new Python.
   - Cost to switch later: low.
3. **nanobind's split mode, Python 3.10+.**
   - Pros: also covers 3.10 and 3.11, and is meant to avoid the stable-ABI slowdown.
   - Cons: new in nanobind 3; nobody here needs 3.10. Not studied further.
   - Cost to switch later: low.

## Decision
**A1, B1, C1**, accepted by the human on 2026-12-23.

A1 and B1 are the only pair that never copies the input, and A1 leaves M7's files alone. For C, the work happens inside batch calls, so a slightly slower call matters less than a wheel matrix that one person has to maintain.

**`add(vectors, ids=None, threads=1)`**
- Checked before any insert: dtype, shape, contiguity, `threads >= 1`, the length of `ids`, negative ids, and whether the batch fits in the remaining capacity.
- Checked per row by `Index::add`: NaN or infinity, vectors that are too large, duplicate ids, the reserved id.
- After the first error no new rows are started. The error is raised once, in the caller. Rows already added stay, and with several threads they can be any rows.
- `ids` may be int64 (NumPy's default) or uint64. `ids=None` counts up from `len(index)`, as in C++, so it can collide with ids the caller chose earlier, with a batch that failed part-way, or with another thread adding with `ids=None`. That raises the duplicate-id error. (The last two were added after the M10a review.)
- `threads=1` adds rows in order, so it builds the same graph as `vindex-bench` with the same seed.

**`search(queries, k, ef, threads=1)`**
- Threads take whole queries and write to separate rows, so the output doesn't depend on `threads` when no insert is running.
- The bindings allocate contiguous result arrays and pad short rows with `NO_LABEL` and infinity. `n × k` is checked for overflow before allocating.
- An `nb::capsule` owns each result, so it outlives the index. Its deleter hands the pointer back to a `std::unique_ptr`; there is no raw `delete`.

**GIL and lifetime**
- All Python objects are read and all results allocated while holding the GIL. It is released only around the C++ work, and worker threads never touch Python.
- The running call keeps the index and the input arrays alive.
- Another Python thread must not write to the input during a call. Only a copy could prevent that, so the docstring says it.
- Ctrl-C takes effect only when the call returns.

**Raw pointers**
- Arrays are taken without a dtype and checked by hand. This also gives better messages than nanobind's "incompatible function arguments".
- One helper turns a checked array into a `std::span`, with a `// SAFETY:` comment on length, alignment and lifetime. Everything after it uses `subspan`.
- `python/` keeps the project's strict `.clang-tidy`. The helper needs no pointer arithmetic, so AGENTS.md's rule has only a one-line exception for it.

**Errors**
- `InvalidArgument` is registered as `vindex.InvalidArgument`, a subclass of `ValueError`. Wrong dtype or layout is a `TypeError`. `std::bad_alloc` becomes `MemoryError`.
- This corrects ADR 0011, which says `ValueError` comes for free: nanobind maps `std::runtime_error` to `RuntimeError`.

**Build**
- `python/CMakeLists.txt` includes the repo root with tests off and position-independent code on. Shared build files barely change.
- The library is a normal optimised target. nanobind's size optimisation applies to the binding module; check in M10a that it doesn't reach the library.
- The distribution is called `vindex-hnsw` and imported as `vindex`, because PyPI's `vindex` is an unrelated project. (Added 2026-12-23 after the M10b review.)
- Wheels only, no source distribution, because `python/` builds from files above it.

## Consequences
- Easier: large arrays go in without a copy; one wheel per platform; M7 and M10 don't collide in the core.
- Harder:
  - a failed batch add needs a retry by the caller. The docstring must explain it: add the rows again one at a time under the same ids and ignore duplicate-id errors;
  - the worker loop exists twice, in `add_batch` and in the bindings;
  - callers with float64 embeddings must convert them first.
- Revisit if:
  - callers need all-or-nothing batches (then A2, after M7);
  - M11's server needs a C++ batch add with ids, which would also favour A2;
  - single-query calls from Python turn out to be dominated by call overhead (then C2 or C3);
  - someone needs Python 3.10 or 3.11 (then C3).

## Interview angle
- **Q: How does Python search run in parallel despite the GIL?**
  A: The bindings read the arrays while holding the GIL, then release it and run C++ threads over the queries. Those threads never touch Python objects, and each writes only its own result rows. Searches in the index don't lock each other out, so other Python threads can search or add at the same time.
- **Q: Why reject float64 instead of converting it?**
  A: Converting makes a hidden copy, 512 MB for SIFT1M, and rounds the values. The error tells the caller the one-line fix, so the cost shows up in their code. Loosening this later is easy, but tightening it would break users.
- **Q: What happens if row 500 of a batch is bad?**
  A: Array-level problems such as shape, dtype and capacity are caught before anything is inserted. A bad value in one row stops the batch and raises one error, and rows already added stay. The alternative was to check every row first through a new C++ function, which meant a copy or a new public type.
