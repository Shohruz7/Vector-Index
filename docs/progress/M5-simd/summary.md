# M5: what was built (SIMD kernels, dispatch, micro-benchmarks, callgrind gate)

Branch `task/M5-simd-kernels` · task file `docs/tasks/M5.md` · ADRs 0002 (new), 0010 (Amendment 4), 0011 · status: **done** (PR #10 merged 2026-12-23)

## The pieces
| Piece | Where | What it does |
|---|---|---|
| Kernels | `src/distance/{scalar,neon,avx2,avx512}.cpp` | L2² and dot on raw pointers, 4 vector accumulators; AVX-512 uses a masked tail, the others a scalar one |
| Dispatch | `src/distance/{kernels.hpp,dispatch.cpp}` | Picks the best kernels once per process; `VINDEX_FORCE_SCALAR=1` forces scalar |
| Symbol check | `scripts/check_simd_symbols.sh` | Fails if an AVX object defines a weak function the linker could use program-wide |
| Kernel tests | `tests/kernels_test.cpp`, `dispatch_test.cpp` | Every kernel against scalar and a double reference; `VINDEX_REQUIRE_KERNELS` turns a skip into a failure |
| Micro-benchmarks | `benchmarks/distance_bench.cpp`, `bench/kernels.py` | `make bench-kernels` writes `bench/results/kernels-*.json` |
| SIMD on/off | `bench/sweep.py`, `analyze.py` | Grid variant `{"kernel": "scalar"}`, in the CI smoke grid |
| Gate | `tools/perf_driver.cpp`, `bench/perf_gate.py`, `.github/workflows/perf.yml` | `make perf`: instruction counts of insert and search against the merge base, limit +5% |
| CI | `.github/workflows/ci.yml` | Required kernels per runner, forced-scalar run, AVX-512 under Intel SDE, `neon.cpp` lint on ARM |

## Where each kernel has been tested
| Kernel | Tested on |
|---|---|
| NEON | Mac (ASan/UBSan, TSan, Release); Linux arm64 with gcc |
| AVX2 | Mac through Rosetta; Linux x86-64 container with gcc (Release) and clang (ASan/UBSan) |
| AVX-512 | CI under Intel SDE (gcc, Release): 5 of 5 kernel tests ran and passed |

Acceptance criteria are ticked in `docs/tasks/M5.md`; only the optional SIFT1M run was not done.
