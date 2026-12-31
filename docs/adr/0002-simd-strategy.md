# 0002. SIMD strategy: raw intrinsics per target, dispatched at run time

Status: accepted
Date: 2026-12-23 (accepted 2026-12-23)

## Context
Search and build spend much of their time in two functions, L2² and dot product, called once per visited neighbour (about 1,000 times per query at ef 48 on SIFT1M, `docs/progress/M4-ablations/results.md`). They need to use the CPU's vector units on:
- x86 servers and laptops (AVX2 + FMA; AVX-512 on newer ones, including the c7i benchmark machine);
- ARM (NEON on the Apple M5 and on Graviton3, c7g).

Constraints:
- **One binary per architecture must run on any CPU of that architecture** (Python wheels in M10, server image in M11), so no `-march=native`. An unsupported instruction kills the process.
- **Correctness before speed:** each kernel must match scalar, under ASan and UBSan, on both architectures.
- **Few kernels:** two f32 functions now, a few int8 ones in M7.
- One developer; new dependencies need a reason; C++20 with gcc and clang.
- Writing the kernels by hand is part of the project's purpose (SPEC §1, §2).

What we already know: the portable scalar kernels keep 8 accumulators, and clang vectorises them to 4-lane NEON `fmla` loops on the Mac. Hand-written NEON must beat that, not a one-float-at-a-time loop.

## Options
1. **Raw intrinsics, one `.cpp` per target, runtime dispatch.** Each file is compiled with its own flags; the best supported kernel is chosen once at run time.
   - Pros: no dependency; full control of accumulators, FMA and tails; easy to inspect; `clang-tidy` already confines it to `src/distance/`.
   - Cons: each function is written three times plus scalar; dispatch and the "no leaked instructions" rule are ours to get right.
   - Cost to switch later: low. Only `src/distance/` changes.
2. **A portable SIMD library (Highway or xsimd).** Kernels are written once against a vector type.
   - Pros: one source for all targets, extra targets such as SVE almost free. Highway includes runtime dispatch.
   - Cons: a new dependency in the core library, its macros and idioms to learn, and target-specific instructions (int8 dot products in M7) still need special care. It hides the part this project is meant to show.
   - Cost to switch later: low, same boundary.
3. **`std::experimental::simd`.**
   - Pros: close to a future standard, no third-party code.
   - Cons: experimental, support differs between standard libraries (libc++ on the Mac against libstdc++ on Linux), and no runtime dispatch.
   - Cost to switch later: low, but it risks blocking on toolchains.
4. **Scalar code only, compiled several times with different flags.** The compiler vectorises the existing loops for each target.
   - Pros: almost no code; already works on ARM.
   - Cons: speed depends on compiler and version, and can regress silently. The 8 accumulators fill one AVX2 register, so FMA latency limits the loop unless the scalar code is widened.
   - Cost to switch later: low.

## Decision
**Option 1**, accepted by the human on 2026-12-23. The kernel set is small enough that writing it three times is cheap, and it needs no dependency. Option 4 is the baseline that it has to beat.

The rules:
- **Files:** `avx2.cpp` (`-mavx2 -mfma`), `avx512.cpp` (`-mavx512f`), `neon.cpp` (baseline). Each body sits behind an architecture `#if`, so every file compiles everywhere.
- **Interface:** kernels are `noexcept` functions taking two `const float*` and a length. This is a deliberate exception to ADR 0011's "views are `std::span`", inside `src/distance/` only. The public wrappers keep `std::span` and assert equal lengths.
- **No leaked instructions:** the x86 kernel files include only what the intrinsics need and define no inline or template functions with external linkage. Otherwise the linker could keep their AVX-512 copy of, say, a `std::span` member for the whole program. A test checks the object files for defined weak functions, allowing only clang's `__clang_call_terminate`, which any `noexcept` function can emit.
  - Checked 2026-12-23 with Apple clang targeting x86-64: a sample AVX-512 kernel taking `std::span` left weak copies of `size()`, `data()` and `operator[]` in its object at `-O0`, and none at `-O3`. The pointer version left only `__clang_call_terminate`. The leaked copies in that sample held no vector instructions, so it would not have crashed; nothing guarantees that for other code or compilers.
- **int8 kernels (M7):** the AVX-512 table uses the AVX2 int8 functions, because a 16-bit multiply-add on 512-bit registers needs AVX-512BW and we require only F. So AVX-512 is selected only if AVX2 and FMA are there too.
- **Loads and tails:** unaligned loads, so there is no alignment precondition (our rows are 64-byte aligned anyway). Nothing is read past `n`; AVX-512 uses masked loads, the others a scalar tail.
- **Accumulators:** at least 4 independent vector accumulators in the main loop, so additions overlap instead of waiting for each other, and rounding error is no worse than scalar's.
- **Selection:** AVX-512F, else AVX2 and FMA together, else scalar; NEON on aarch64. Only AVX-512F is required, so any AVX-512 CPU qualifies. The rule is a pure function of CPU features, so it can be tested anywhere.
- **Dispatch:** a table of function pointers in a function-local `static`, read on each distance call. `VINDEX_FORCE_SCALAR` (anything except empty or `0`) selects scalar. `VINDEX_KERNEL=<name>` (M12b) selects a named kernel the CPU supports, so AVX2 can be compared with AVX-512 on one machine; the library ignores any other value, while `vindex-bench` stops with an error. The choice is fixed for the life of the process.

**Why dispatch per distance call and not once per search?** It leaves the graph code untouched. The cost is a check that the static is initialised plus an indirect call. We haven't measured it. M5 does, at 96 to 1536 dims, by comparing the public functions with direct kernel calls.

## Consequences
- Easier: one binary for all CPUs; new targets are one file and one table entry; tests can run every supported kernel in one process.
- Harder:
  - a change to one kernel must be repeated in the others;
  - no single machine runs everything, so CI needs x86 and ARM runners, plus an emulator for AVX-512;
  - the compiler can't inline a kernel into the graph loop.
- Results can differ between kernels: different lane counts round differently, so real-valued data may give slightly different graphs. A fixed seed is reproducible only for the same kernel and build.
  - This is not entirely new. The scalar kernels already compile to fused multiply-adds on ARM, which baseline x86-64 doesn't have, so the two architectures can already round differently. What is new is that two x86 CPUs running the same binary can differ.
  - SIFT is unaffected: all of SIFT1M's base and query values are integers with squared norms up to 261,482, so its L2² distances are exact in float.
- Revisit if:
  - dispatch takes more than 1% of a query at 128 dims (then choose the kernel once per search and pass it down). Amended 2026-12-23, approved by the human: the limit was 5% of a single distance call, and M5 measured slightly more than that. But the cost is a fraction of a nanosecond per call and a SIFT1M query makes about 1,000 calls, so it is well under 1% of a query;
  - hand-written NEON doesn't measurably beat the compiler's version (then drop `neon.cpp` and keep scalar on ARM);
  - AVX-512 is slower than AVX2 end to end on c7i in M12 (then change the preference order);
  - more targets such as SVE are needed (then reconsider Highway).

## Measured on c7i (M12b, 2026-12-30)
AVX-512 stays first. In the SIFT1M ablation on a c7i.2xlarge, AVX2 ran at 0.899 to 0.915 times the AVX-512 QPS at equal recall (ef 32 to 128, three paired rounds) and built 1.08× slower; the scalar kernels ran at 0.587 to 0.626 times. File: `bench/results/sweep-sift1m-sift1m-ablation-c7i.2xlarge-20261230-814b154.json`. On Graviton3, scalar ran at 0.942 to 0.959 times NEON (`…-c7g.2xlarge-…`), so hand-written NEON gains little there but still measurably: `neon.cpp` stays.

## Interview angle
- **Q: How does the runtime dispatch work, and why not compile with `-march=native`?**
  A: Each kernel file is compiled for its own instruction set, and on first use we ask the CPU what it supports and store pointers to the best kernels. `-march=native` ties the whole binary to the build machine's CPU, so a wheel built on an AVX-512 machine would crash with an illegal instruction on an older one.
- **Q: What can go wrong when files in one program use different `-m` flags?**
  A: An inline function from a shared header gets compiled in both, and the linker keeps only one copy. If it keeps the AVX-512 one, ordinary code crashes on an older CPU even though dispatch was correct. We keep shared inline code out of those files and test the object files for weak symbols.
- **Q: Why several accumulators instead of one?**
  A: A fused multiply-add takes several cycles to finish, but the CPU can start new ones every cycle. With one accumulator each step waits for the last; with four or more, they overlap. Shorter sums also reduce rounding error.
