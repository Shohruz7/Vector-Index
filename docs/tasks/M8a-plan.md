# M8a implementation plan: file format, save, load, corruption tests, fuzzing

Status: approved 2026-12-24.

## Context
An index lives only in memory, and SIFT1M takes minutes to build. M8a adds `Index::save` and `Index::load` with the file format of ADR 0007 (accepted 2026-12-24). A kill during a save must never leave a corrupt index, and a bad file must never cause undefined behaviour.

Task: `docs/tasks/M8.md`, M8a part. `open_mmap`, Python and measurements are M8b. Branch: `task/M8-persistence`.

## Choices the ADR leaves open
| Point | Choice | Why |
|---|---|---|
| Fuzzing past the CRCs | The fuzz target recomputes the CRCs of each input, then calls the public `Index::load` | No "skip checks" switch in the library |
| What the fuzz target does | load, one search, one `add` (f32), via a small temporary file | `add` is what a duplicate neighbour would break |
| Fault injection in `save` | An internal `FileOps` struct of function pointers (write, sync, rename, sync directory), as `WriteFn` does today | Every failure is testable without a special disk |
| Which graphs can be saved | `DefaultGraph` only (`requires` clause) | The ablation variants are out of scope |
| New file's permissions | Normal (0666 minus umask) | It is a user's file, unlike the 0600 scratch file |
| A symlink as target | The link is replaced, not followed. Documented | That is what `rename` does |
| Fixture files | f32 and int8, small-integer L2 data; the test also checks that saving the same index gives the same bytes | Pins the writer as well as the reader, on every CI platform |

## Interfaces
```cpp
// include/vindex/index.hpp
void save(const std::filesystem::path& path) const;           // IoError, bad_alloc
[[nodiscard]] static Index load(const std::filesystem::path&); // IoError, FormatError, bad_alloc

// src/persist/crc32c.hpp        (M11's WAL reuses it)
std::uint32_t crc32c(std::span<const std::byte> bytes, std::uint32_t crc = 0) noexcept;

// src/persist/format.hpp        pure functions, no I/O
struct Header { /* the ADR's fields + section table */ };
Header decode_header(std::span<const std::byte> file, std::string_view name);   // load steps 1-3
std::array<std::byte, 4096> encode_header(const Header&);
std::vector<Section> layout(const Header&, std::uint64_t level_sum);            // checked arithmetic

// src/persist/atomic_file.hpp   <path>.tmp; removed by the destructor unless commit() renamed it
class AtomicFile { void write(bytes); void write_header(bytes); void commit(); };

// src/persist/index_file.hpp
void write_index(const path&, const IndexImage&, const FileOps& = posix_ops);
class IndexFile { static IndexFile open(const path&); /* checked views of each section */ };

// src/graph/hnsw.hpp
template <class Source> void restore(const Source&);  // fresh graph only; Source is already checked
// src/graph/level.hpp
void skip(std::uint64_t n);                           // advances the generator
```

## Files
- **New:** `src/persist/{crc32c,format,atomic_file,index_file}.{hpp,cpp}`; `fuzz/load_index.cpp`, `fuzz/replay_main.cpp`, `fuzz/restamp.hpp` (shared with the tests); `tests/{crc32c,index_file,save_load,save_crash}_test.cpp`; `tests/data/index-v1-{f32,int8}.vidx`, which are also the fuzz seeds; `.gitattributes` (`*.vidx binary`).
- **Changed:** `src/persist/mapped_rows.*` (rows may start at an offset inside a larger mapping), `src/index_core.hpp`, `src/index.cpp`, `src/graph/{hnsw,level}.hpp`, `include/vindex/index.hpp`, `CMakeLists.txt`, `CMakePresets.json` (`fuzz` preset), `ci.yml`, `nightly.yml`.
- **Reused:** `detail::write_all` and `Unmap` (`src/persist/`), `check_vector` and `validated` (`src/index_core.cpp`), `check_invariants` and `graph_diff` (`tests/`), `quant::ScalarQuantizer`, the `RLIMIT_FSIZE` test pattern (`tests/mapped_rows_test.cpp`).

## Steps
Each ends with `make lint && make test-fast` passing, then a commit.

1. **CRC-32C** (table-driven, 8 bytes at a time). Tests: the published value for `"123456789"` (`0xE3069283`), the RFC 3720 examples, and any split into pieces gives the same result.
2. **Header and layout.** Tests: encode/decode round trip; exact byte offsets from the ADR; a newer version is reported as newer; sizes that overflow are rejected.
3. **`AtomicFile`, and `MappedRows` over part of a mapping.** Tests: each `FileOps` failure up to the rename leaves the old file unchanged and no `.tmp`; a failed directory sync throws with the new file in place; a leftover `.tmp` is overwritten; the target is a directory; the directory is missing.
4. **`save()`** for f32 and int8, under the writer gate. Tests: section bytes of a tiny index; two saves are identical; `RLIMIT_FSIZE` failure.
5. **`load()`** with every check in ADR 0007, then `restore`. Tests:
   - round trip for each metric and encoding: identical results, `size`, `params`, `stats`; empty and single-vector indexes; a RapidCheck property over random small indexes;
   - half build, save, load, add the rest = uninterrupted build (`graph_diff`);
   - an id gap (failed parallel insert) survives, and its label can be used again;
   - one test per structure check, on a file with corrected CRCs.
6. **Corruption, crash, concurrency.** Tests:
   - flip each byte and cut at each length of a small f32 and int8 file: always `FormatError` naming path and section;
   - fork a child that keeps saving index A and B over one path, `SIGKILL` it at a random moment, 100 times: the file always loads as A or B. The test also requires that some kills landed mid-save;
   - searches and `add()` during `save()`; `make test-tsan`;
   - siftsmall: same ids and recall after a reload;
   - commit the fixtures and their test.
7. **Fuzz target.** The replay program runs the seeds as a normal test in every build. CI: 60 seconds per PR, 10 minutes nightly (Linux, clang). Locally: a 10-minute run in an Ubuntu container (Docker works here).
   - Proof that it gets past the CRCs: temporarily remove the duplicate-neighbour check and confirm that the fuzzer finds it. That edit is never committed.
8. **Wrap:** API docs, `docs/progress/M8-persistence/`, ADR 0003 and 0004 one-liners, `reviewer` subagent, merge `origin/main`, full checks.

## Pitfalls found in the code
- `IndexCore` is explicitly instantiated for every ablation graph, so `save` and `load` need the `requires` clause to compile.
- `graph_.ids_end()` can be one more than `next_id_` after a rolled-back insert. Save uses `next_id_`.
- `labels_` keeps the old label of a gap. Save writes the gap marker instead.
- Slots after a list's count hold old ids in memory. Save writes zeros.
- `validated()` throws `InvalidArgument`; for a file that must become `FormatError`.
- An int8 load must not allocate the f32 matrix (capacity × dims).

## Risks and early checks
| Risk | Check |
|---|---|
| The fixture bytes differ between compilers or CPUs | Small-integer L2 data keeps distances exact. CI shows it on 4 platforms; if int8 rounding differs, compare search results only |
| Byte-flip tests are slow on ARM gcc with ASan | Measure in step 6; the file is only a few KB. Shrink it if a test exceeds 10 s |
| `F_FULLFSYNC` makes the crash test slow on the Mac | Measure first; scale the kill delay to the measured save time |
| A valid file with a huge capacity asks for huge memory | `load` throws `bad_alloc`; the fuzz target skips inputs above 64 MB |
| Another program edits the file during a load | Not supported; documented |
| Search gets slower | The search code doesn't change; the callgrind gate confirms it in CI |

## Verification
1. `make lint && make test`, then `make test-tsan`.
2. A 10-minute fuzz run in the container with no findings, plus the planted-bug check.
3. Walk the M8a criteria in `docs/tasks/M8.md` one by one, naming the test for each.
4. `reviewer` subagent on the diff; fix blocking findings.
5. The human pushes and opens the PR. The criteria that need CI (x86 and ARM fixtures, the perf gate) are ticked after that.

No benchmarks, paid runs or new dependencies.
