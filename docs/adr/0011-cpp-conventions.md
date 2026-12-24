# 0011. C++ conventions: error handling, ownership, raw pointers

Status: accepted
Date: 2026-12-08 (accepted 2026-12-09)

## Context
Vector-Index is a C++20 library with three kinds of caller:
- the `vindex-bench` CLI and the tests;
- Python bindings (M10), through nanobind;
- an HTTP server (M11).

Many operations can fail for reasons the caller didn't control: a truncated dataset file, a corrupt index file, a missing path. Callers also make mistakes: `k == 0`, a dimension mismatch, `threads == 0`. Every one of these has to surface as a precise, typed error. None may crash, and none may leave a sanitizer report.

Separately, the hot paths (distance kernels, graph traversal) must not pay for error handling, and raw-pointer code has to be confined so ASan, UBSan and review can focus on it.

Constraints:
- C++20. `std::expected` is C++23, so it isn't available without changing the language standard.
- One developer.
- The rule is "no new dependency without a reason".

## Options
1. **Exceptions at API boundaries.** A small typed hierarchy rooted at `vindex::Error : std::runtime_error`.
   - Pros: standard C++20 with no dependency. It works from constructors and factory functions (`Index::load`). nanobind translates C++ exceptions to Python exceptions automatically, and the server can map types to HTTP status codes in one place.
   - Cons: hidden control flow, and the cost is non-zero on the throw path. That's irrelevant here because errors are rare and never in the hot loop.
   - Cost to switch later: moderate, since every throwing call site would change.
2. **`tl::expected<T, Error>` results.**
   - Pros: errors are explicit in signatures, the compiler forces handling, and the API mirrors C++23 `std::expected`.
   - Cons: a new dependency, boilerplate at every call, awkward in constructors, and the Python bindings would need manual translation.
   - Cost to switch later: moderate.
3. **Move to C++23 and use `std::expected`.**
   - Pros: no dependency.
   - Cons: it changes a project-wide rule ("C++20") stated in AGENTS.md and SPEC.md, needs newer toolchains, and has the same ergonomic cost as option 2.

## Decision
**Option 1: exceptions**, chosen in the M1 planning session and accepted by the human on 2026-12-09.

The rules:
- **Recoverable errors throw a `vindex::Error` subclass.** That covers bad files, I/O and invalid arguments at the public API:
  - `IoError`: a file can't be opened or read. The message includes the path and the OS error text.
  - `FormatError`: the bytes are wrong. The message includes the path, byte offset and row where known.
  - `InvalidArgument`: the caller passed something that violates a documented precondition of a public function.

  Messages state what was expected and what was found, e.g. `"base.fvecs: row 17 at byte 8772 has dim 64, expected 128"`.
- **Hot-path internal preconditions are `assert`s, not throws.** Distance kernels and inner search loops are `noexcept` and check lengths with `assert` (active in the Debug + ASan/UBSan build that runs every test). Public entry points validate once before entering the hot loop.
- **Exceptions never cross a thread boundary silently.** A worker thread catches, stores in a `std::exception_ptr`, and the caller rethrows after join.
- **Ownership: RAII only.** No raw `new`/`delete`. Owning buffers are `std::unique_ptr` (with a custom deleter for aligned allocation) or standard containers. Views are `std::span`, never pointer plus length.
- **Raw pointers, pointer arithmetic, `reinterpret_cast` and intrinsics** are allowed only in `src/distance/` and `src/persist/` (enforced by `.clang-tidy`), plus the one NumPy-to-`std::span` helper in `python/` ([ADR 0013](0013-python-bindings.md)). Every such block carries a `// SAFETY:` comment naming the invariant it relies on (length, alignment, lifetime).
  - The one aligned allocation call (`::operator new(bytes, std::align_val_t)`) lives in `src/storage/aligned_alloc.cpp` and is wrapped immediately in a `std::unique_ptr`.
- **Binary decoding** never casts a byte buffer to a struct. Integers and floats are decoded field by field, little-endian, with `std::bit_cast`.

## Consequences
- Easier: precise error messages everywhere; Python gets `RuntimeError` for free, and `ValueError` for `InvalidArgument` through an explicit registration (corrected 2026-12-23, [ADR 0013](0013-python-bindings.md)); tests use `EXPECT_THROW` plus a message check.
- Harder: callers must remember that public functions can throw (documented on each one). The server must catch at the request boundary.
- Revisit if: the project moves to C++23 (then consider `std::expected` for the persistence load path), or profiling shows exception-related code-size issues in hot paths (unlikely; they're `noexcept`).

## Interview angle
- **Q: Why exceptions rather than error codes in a performance-sensitive library?**
  A: The hot loops (distance kernels, graph traversal) are `noexcept` and validated once at the API boundary, so they pay nothing. Exceptions only appear on rare paths like loading a corrupt file, where they give typed, precise errors that propagate cleanly through constructors and into Python via nanobind.
- **Q: How do you stop an exception in a worker thread from being lost or calling `std::terminate`?**
  A: Each worker catches everything into a `std::exception_ptr`. After the `std::jthread`s join, the caller rethrows the first one. No exception escapes a thread function.
- **Q: How do you keep raw-pointer code safe?**
  A: It's confined to two directories by clang-tidy configuration. Each unsafe block states its invariant in a `// SAFETY:` comment, and the whole suite runs under ASan and UBSan in CI on x86 and ARM.
