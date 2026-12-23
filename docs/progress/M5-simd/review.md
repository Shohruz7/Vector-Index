# M5: review

Reviewer subagent on `223a886..ee0e26f`: 3 blocking, 4 should-fix, 4 nits. No bug found in the kernels or dispatch. Fixed in f7743fb unless noted.

## Fixed
- **B1** The gate passed when both sides ran scalar: any scalar measurement is now an error.
- **B2** The SIMD on/off sweep could compare scalar with scalar: the merge now fails.
- **B3** AVX-512 reads past the end were not checked: guard page test added.
- **S4** Micro-benchmark files lacked power state and sanitizers and could record the wrong commit: both recorded, and the script builds the binary itself.
- **S5** A PR could change the gate's workload: both sides use the PR's driver.
- **S6** The integer-data rule was missing from ADR 0010: Amendment 4, enforced in `sweep.py`.
- **S7** A test comment overclaimed, and recall 0.969 was not asserted: both corrected.
- Nits: SDE step fails if no test ran; unknown names in `VINDEX_REQUIRE_KERNELS` fail; dependency order.
- Not changed: a universal macOS build (`arm64;x86_64`) gets no AVX flags and fails to compile. Handle it with the wheels in M10.

## Read closely
1. `src/distance/avx512.cpp`: the masked tail, and why it never reads past `n`.
2. `src/distance/dispatch.cpp`: selection, and the function-local `static`.
3. `src/distance/kernels.hpp` header comment and `scripts/check_simd_symbols.sh`: why inline functions in AVX files are dangerous.

## Checked on the first CI run (PR #10): all three held
- the SDE step shows the AVX-512 tests as `OK`, not skipped;
- the perf job prints `kernel: avx2` and "NOT COMPARED" (expected on this PR only);
- the ARM clang job lints `neon.cpp`.
