# Every dependency is pinned to an exact commit, with its release tag in a comment.
# Add new ones here (with a one-line reason in the PR), never with an unpinned branch.
# SYSTEM: their headers are included as system headers, so our -Wconversion/-Werror and
# clang-tidy checks apply to our code only.
include(FetchContent)

# nlohmann/json: results JSON in tools/vindex-bench (and request parsing in server/, M11). Never
# linked into the core library. Alternative considered: a hand-rolled writer (escaping and float
# formatting become ours to get right; M11 needs a parser anyway). Pinned by release tarball hash.
FetchContent_Declare(nlohmann_json
  URL      https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
  URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa  # v3.12.0
  SYSTEM
)
FetchContent_MakeAvailable(nlohmann_json)

# cpp-httplib: the HTTP server (ADR 0016, which compares Drogon, Boost.Beast and gRPC). One header.
# Its own CMake would look for OpenSSL and compression libraries, so it isn't run (SOURCE_SUBDIR).
# It has had many security fixes: check its advisories before each release and when changing the pin.
if(VINDEX_BUILD_SERVER)
  FetchContent_Declare(httplib
    GIT_REPOSITORY https://github.com/yhirose/cpp-httplib.git
    GIT_TAG        573302761d94ac186b892938e112fec4e337f6da  # v0.72.0
    SOURCE_SUBDIR  not-used
  )
  FetchContent_MakeAvailable(httplib)
endif()

if(NOT VINDEX_BUILD_TESTS)
  return()
endif()

# GoogleTest: unit tests.
FetchContent_Declare(googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG        b514bdc898e2951020cbdca1304b75f5950d1f59  # v1.15.2
  SYSTEM
)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

# RapidCheck: property tests with shrinking (M1: distance kernels vs. a double reference; later:
# SIMD == scalar, graph invariants). Alternative considered: hand-rolled random loops, which
# don't shrink failures to a minimal case. RapidCheck has no release tags; pinned to master.
FetchContent_Declare(rapidcheck
  GIT_REPOSITORY https://github.com/emil-e/rapidcheck.git
  GIT_TAG        2c3c4365aca21ef4e612768fdc95b1ce8b39a651  # master, 2026-12-08
  SYSTEM
)
set(RC_ENABLE_GTEST ON CACHE BOOL "" FORCE)
set(RC_INSTALL_ALL_EXTRAS OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(rapidcheck)

# Google Benchmark: per-kernel micro-benchmarks (M5, SPEC §6.2). Alternative considered: hand-written
# timing loops, which would need their own calibration and repetition statistics.
FetchContent_Declare(googlebenchmark
  GIT_REPOSITORY https://github.com/google/benchmark.git
  GIT_TAG        192ef10025eb2c4cdd392bc502f0c852196baa48  # v1.9.5
  SYSTEM
)
set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googlebenchmark)
