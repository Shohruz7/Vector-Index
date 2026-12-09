# M1: decisions

| # | Decision | Why | Alternatives |
|---|---|---|---|
| 1 | **Exceptions** at the API boundary; hot kernels are `noexcept` + `assert` | C++20 (no `std::expected`), works in constructors, nanobind maps them to Python | `tl::expected` (new dep), C++23 |
| 2 | **nlohmann/json** v3.12.0, used only by `tools/` | correct escaping and number formatting; the M11 server needs a parser | hand-rolled writer |
| 3 | **RapidCheck** pinned to a master commit (it has no tags) | shrinking property tests | hand-rolled random loops |
| 4 | Rows padded to **64 B** in `Matrix` | aligned SIMD loads in M5, one cache line | unpadded rows |
| 5 | Scalar kernels use **8 accumulators** | worst-case error ≈ (n/8)·ε fits 1e-5 at d=1024; lets the compiler vectorise without `-ffast-math` | single accumulator |
| 6 | dot/cosine tolerance: \|f − ref\| ≤ 1e-5·Σ\|aᵢbᵢ\| | plain relative error is unbounded under cancellation for any float code | plain relative error |
| 7 | Brute-force ties broken by **smaller id** | deterministic, so MT == ST exactly | unspecified order |
| 8 | Results: `bruteforce-<ds>-t<threads>-<date>-<sha>.json`, **never overwritten** (`-r2`) | CONVENTIONS rule 2; ST and MT runs on the same day stay distinct | overwrite |
| 9 | `git_dirty` counts **tracked** files only | results files written into `bench/results/` must not mark later runs dirty | include untracked |
| 10 | Checksums are **trust on first use**, then pinned in `scripts/checksums.txt` | TEXMEX publishes no checksums | none |
| 11 | C++ HDF5 reader **deferred**; the `VINDEX_HDF5` switch fails configure if ON | not needed for M1; GloVe goes through Python (h5py) | implement now (needs libhdf5) |
| 12 | `.gitignore`: `data/` → `/data/` | the unanchored rule hid `src/data/` from git | — |
| 13 | CMake minimum 3.24 → **3.25** | `FetchContent … SYSTEM`, so dependency headers don't trip `-Werror` | per-target include hacks |

ADR 0011 (`docs/adr/0011-cpp-conventions.md`) records #1 and the ownership/raw-pointer rules. **It's status `proposed`: accept it or edit it.**
