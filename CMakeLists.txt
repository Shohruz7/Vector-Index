cmake_minimum_required(VERSION 3.25)  # 3.25: FetchContent SYSTEM
project(vindex VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(VINDEX_SANITIZE "" CACHE STRING "Sanitizers to enable: empty, address,undefined or thread")
option(VINDEX_WERROR "Treat warnings as errors" ON)
option(VINDEX_BUILD_TESTS "Build tests" ON)
option(VINDEX_BUILD_SERVER "Build the HTTP server; the tests need it" ON)
option(VINDEX_FUZZ "Build the libFuzzer target (clang on Linux; preset fuzz)" OFF)
option(VINDEX_HDF5 "Build the C++ HDF5 dataset reader" OFF)
if(VINDEX_HDF5)
  # M1 ships the switch only; GloVe (HDF5) is read by the Python harness for now.
  message(FATAL_ERROR "VINDEX_HDF5=ON: the C++ HDF5 reader is not implemented yet (see docs/PROGRESS.md, Later)")
endif()

# Warnings and sanitizers apply to our targets only, never to fetched dependencies.
add_library(vindex_options INTERFACE)
target_compile_options(vindex_options INTERFACE -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion)
if(VINDEX_WERROR)
  target_compile_options(vindex_options INTERFACE -Werror)
endif()
if(VINDEX_SANITIZE)
  target_compile_options(vindex_options INTERFACE -fsanitize=${VINDEX_SANITIZE} -fno-omit-frame-pointer -fno-sanitize-recover=all)
  target_link_options(vindex_options INTERFACE -fsanitize=${VINDEX_SANITIZE})
endif()

include(cmake/Dependencies.cmake)

# ---- library -------------------------------------------------------------
add_library(vindex
  src/version.cpp
  src/storage/aligned_alloc.cpp
  src/distance/scalar.cpp
  src/distance/dispatch.cpp
  src/distance/neon.cpp
  src/distance/avx2.cpp
  src/distance/avx512.cpp
  src/quant/scalar_quantizer.cpp
  src/persist/crc32c.cpp
  src/persist/crc32c_arm.cpp
  src/persist/crc32c_x86.cpp
  src/persist/format.cpp
  src/persist/index_file.cpp
  src/persist/mapped_rows.cpp
  src/persist/environment.cpp
  src/persist/posix_file.cpp
  src/persist/process.cpp
  src/data/metric.cpp
  src/data/vecs.cpp
  src/data/hdf5.cpp
  src/data/brute_force.cpp
  src/data/recall.cpp
  src/filter/tag_index.cpp
  src/graph/hnsw.cpp
  src/index.cpp
  src/index_core.cpp
)
# Only these files may use instructions beyond the baseline CPU; dispatch.cpp and crc32c.cpp decide at
# run time whether to call them (ADR 0002). Never -march=native.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64" OR CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64")
  set(VINDEX_X86 ON)
  set_source_files_properties(src/distance/avx2.cpp PROPERTIES COMPILE_OPTIONS "-mavx2;-mfma")
  set_source_files_properties(src/distance/avx512.cpp PROPERTIES COMPILE_OPTIONS "-mavx512f")
  set_source_files_properties(src/persist/crc32c_x86.cpp PROPERTIES COMPILE_OPTIONS "-msse4.2")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
  set_source_files_properties(src/persist/crc32c_arm.cpp PROPERTIES COMPILE_OPTIONS "-march=armv8-a+crc")
endif()
target_include_directories(vindex
  PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_definitions(vindex PUBLIC VINDEX_VERSION="${PROJECT_VERSION}")
target_link_libraries(vindex PRIVATE vindex_options)

# ---- server --------------------------------------------------------------
# Collections with a write-ahead log (ADR 0015).
add_library(vindex_server_lib STATIC
  server/api.cpp
  server/collection.cpp
  server/collections.cpp
  server/settings.cpp
  server/wal.cpp
  server/wal_format.cpp
)
target_include_directories(vindex_server_lib
  PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/server ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(vindex_server_lib PUBLIC vindex PRIVATE nlohmann_json::nlohmann_json vindex_options)

if(VINDEX_BUILD_SERVER)
  # The HTTP server (ADR 0016). Only http_server.cpp includes httplib.h.
  find_package(Threads REQUIRED)
  target_sources(vindex_server_lib PRIVATE server/http_server.cpp server/metrics.cpp
    server/service.cpp server/uploader.cpp)
  target_include_directories(vindex_server_lib SYSTEM PRIVATE ${httplib_SOURCE_DIR})
  target_link_libraries(vindex_server_lib PUBLIC Threads::Threads)
  add_executable(vindex-server server/main.cpp)
  target_link_libraries(vindex-server PRIVATE vindex_server_lib vindex_options)
endif()

# ---- tools ---------------------------------------------------------------
# vindex_bench_lib: argument parsing, environment metadata and the brute-force run, as a library
# so the tests can drive it without spawning a process.
add_library(vindex_bench_lib STATIC
  tools/bench_args.cpp
  tools/bench_variant.cpp
  tools/bench_env.cpp
  tools/bench_run.cpp
)
target_include_directories(vindex_bench_lib
  PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/tools
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
string(TOUPPER "${CMAKE_BUILD_TYPE}" _vindex_bt)
string(STRIP "${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${_vindex_bt}}" _vindex_flags)
target_compile_definitions(vindex_bench_lib PRIVATE
  VINDEX_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  VINDEX_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  VINDEX_BUILD_FLAGS="${_vindex_flags}"
  VINDEX_SANITIZERS="${VINDEX_SANITIZE}")
target_link_libraries(vindex_bench_lib PUBLIC vindex nlohmann_json::nlohmann_json PRIVATE vindex_options)

add_executable(vindex-bench tools/vindex_bench.cpp)
target_link_libraries(vindex-bench PRIVATE vindex_bench_lib vindex_options)

# Workload for the callgrind gate (bench/perf_gate.py, `make perf`).
add_executable(vindex-perf-driver tools/perf_driver.cpp)
target_include_directories(vindex-perf-driver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(vindex-perf-driver PRIVATE vindex vindex_options)

# ---- micro-benchmarks ----------------------------------------------------
# Run through bench/kernels.py (`make bench-kernels`), which records the environment.
if(VINDEX_BUILD_TESTS)
  add_executable(vindex-bench-kernels benchmarks/distance_bench.cpp)
  target_include_directories(vindex-bench-kernels PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_link_libraries(vindex-bench-kernels PRIVATE vindex_bench_lib vindex_options
    benchmark::benchmark)
endif()

# ---- fuzzing -------------------------------------------------------------
if(VINDEX_FUZZ)
  add_executable(vindex-fuzz-load fuzz/load_index.cpp)
  target_compile_definitions(vindex-fuzz-load PRIVATE VINDEX_LIBFUZZER)
  target_include_directories(vindex-fuzz-load PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_link_libraries(vindex-fuzz-load PRIVATE vindex vindex_options)
  target_link_options(vindex-fuzz-load PRIVATE -fsanitize=fuzzer)
  add_executable(vindex-fuzz-wal fuzz/read_wal.cpp)
  target_link_libraries(vindex-fuzz-wal PRIVATE vindex_server_lib vindex_options)
  target_link_options(vindex-fuzz-wal PRIVATE -fsanitize=fuzzer)
  add_executable(vindex-fuzz-request fuzz/read_request.cpp)
  target_link_libraries(vindex-fuzz-request PRIVATE vindex_server_lib vindex_options)
  target_link_options(vindex-fuzz-request PRIVATE -fsanitize=fuzzer)
endif()

# ---- tests ---------------------------------------------------------------
if(VINDEX_BUILD_TESTS)
  enable_testing()
  add_executable(vindex_tests
    tests/version_test.cpp
    tests/matrix_test.cpp
    tests/distance_property_test.cpp
    tests/dispatch_test.cpp
    tests/kernels_test.cpp
    tests/quantizer_test.cpp
    tests/code_search_test.cpp
    tests/crc32c_test.cpp
    tests/index_format_test.cpp
    tests/posix_file_test.cpp
    tests/save_load_test.cpp
    tests/remove_test.cpp
    tests/tag_index_test.cpp
    tests/filter_test.cpp
    tests/save_robustness_test.cpp
    tests/mapped_rows_test.cpp
    tests/quantized_index_test.cpp
    tests/loader_test.cpp
    tests/brute_force_test.cpp
    tests/recall_test.cpp
    tests/recall_siftsmall_test.cpp
    tests/bench_cli_test.cpp
    tests/bench_hnsw_test.cpp
    tests/graph_parts_test.cpp
    tests/hnsw_unit_test.cpp
    tests/fair_semaphore_test.cpp
    tests/http_server_test.cpp
    tests/index_test.cpp
    tests/hnsw_property_test.cpp
    tests/hnsw_exception_test.cpp
    tests/hnsw_variants_test.cpp
    tests/hnsw_stats_test.cpp
    tests/concurrency_test.cpp
    tests/recall_hnsw_siftsmall_test.cpp
    tests/parallel_for_test.cpp
    tests/collection_crash_test.cpp
    tests/collection_model_test.cpp
    tests/api_test.cpp
    tests/collection_test.cpp
    tests/collections_test.cpp
    tests/server_process_test.cpp
    tests/settings_test.cpp
    tests/uploader_test.cpp
    tests/wal_format_test.cpp
    tests/wal_test.cpp
  )
  # Tests may include internal headers (src/), e.g. the distance kernels, and the bindings' worker
  # loop (python/src/).
  target_include_directories(vindex_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/python/src)
  # The process that the crash test kills.
  add_executable(vindex-crash-writer tests/crash_writer.cpp)
  target_link_libraries(vindex-crash-writer PRIVATE vindex_server_lib vindex_options)
  add_dependencies(vindex_tests vindex-crash-writer vindex-server)
  target_compile_definitions(vindex_tests PRIVATE VINDEX_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    VINDEX_CRASH_WRITER="$<TARGET_FILE:vindex-crash-writer>"
    VINDEX_SERVER="$<TARGET_FILE:vindex-server>")
  target_include_directories(vindex_tests SYSTEM PRIVATE ${httplib_SOURCE_DIR})  # as a client
  # vindex comes in through vindex_bench_lib (PUBLIC); listing it twice makes Apple ld warn.
  target_link_libraries(vindex_tests PRIVATE vindex_bench_lib vindex_server_lib vindex_options GTest::gtest_main
    rapidcheck_gtest)
  include(GoogleTest)
  gtest_discover_tests(vindex_tests DISCOVERY_MODE PRE_TEST)
  # These replace operator new, so each needs a program of its own. Not under TSan, whose runtime defines
  # the same functions.
  if(NOT VINDEX_SANITIZE STREQUAL "thread")
    add_executable(vindex_alloc_tests tests/tag_alloc_failure_test.cpp)
    target_link_libraries(vindex_alloc_tests PRIVATE vindex vindex_options GTest::gtest_main)
    gtest_discover_tests(vindex_alloc_tests DISCOVERY_MODE PRE_TEST)
    add_executable(vindex_collection_alloc_tests tests/collection_alloc_failure_test.cpp)
    target_link_libraries(vindex_collection_alloc_tests PRIVATE vindex_server_lib vindex_options
      GTest::gtest_main)
    gtest_discover_tests(vindex_collection_alloc_tests DISCOVERY_MODE PRE_TEST)
  endif()
  # The kernels are chosen once per process, so forced scalar needs a process of its own.
  add_test(NAME ForceScalarProcess
    COMMAND vindex_tests --gtest_filter=Dispatch.ActiveKernelFollowsCpuAndEnvironment)
  set_tests_properties(ForceScalarProcess PROPERTIES ENVIRONMENT "VINDEX_FORCE_SCALAR=1")
  add_test(NAME ForceScalarCrcProcess
    COMMAND vindex_tests --gtest_filter=Crc32cKernels.TheActiveVersionFollowsCpuAndEnvironment)
  set_tests_properties(ForceScalarCrcProcess PROPERTIES ENVIRONMENT "VINDEX_FORCE_SCALAR=1")
  add_test(NAME WantedKernelProcess
    COMMAND vindex_tests --gtest_filter=Dispatch.ActiveKernelFollowsCpuAndEnvironment)
  set_tests_properties(WantedKernelProcess PROPERTIES ENVIRONMENT "VINDEX_KERNEL=scalar")
  if(VINDEX_X86)  # falls back, and still passes, on a CPU without AVX2
    add_test(NAME WantedAvx2Process
      COMMAND vindex_tests --gtest_filter=Dispatch.ActiveKernelFollowsCpuAndEnvironment)
    set_tests_properties(WantedAvx2Process PROPERTIES ENVIRONMENT "VINDEX_KERNEL=avx2")
  endif()
  # A result must never be measured on another kernel than the one asked for.
  add_test(NAME BenchRejectsAnUnusableKernel COMMAND vindex-bench --dataset siftsmall)
  set_tests_properties(BenchRejectsAnUnusableKernel PROPERTIES
    ENVIRONMENT "VINDEX_KERNEL=bogus" PASS_REGULAR_EXPRESSION "VINDEX_KERNEL=bogus: this machine")
  # The fuzz target on its seeds, without libFuzzer.
  add_executable(vindex-fuzz-replay fuzz/replay_main.cpp fuzz/load_index.cpp)
  target_include_directories(vindex-fuzz-replay PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_link_libraries(vindex-fuzz-replay PRIVATE vindex vindex_options)
  add_test(NAME FuzzSeedsReplay
    COMMAND vindex-fuzz-replay ${CMAKE_CURRENT_SOURCE_DIR}/tests/data)
  add_executable(vindex-fuzz-wal-replay fuzz/replay_main.cpp fuzz/read_wal.cpp)
  target_link_libraries(vindex-fuzz-wal-replay PRIVATE vindex_server_lib vindex_options)
  add_test(NAME FuzzWalSeedsReplay
    COMMAND vindex-fuzz-wal-replay ${CMAKE_CURRENT_SOURCE_DIR}/fuzz/wal_seeds)
  add_executable(vindex-fuzz-request-replay fuzz/replay_main.cpp fuzz/read_request.cpp)
  target_link_libraries(vindex-fuzz-request-replay PRIVATE vindex_server_lib vindex_options)
  add_test(NAME FuzzRequestSeedsReplay
    COMMAND vindex-fuzz-request-replay ${CMAKE_CURRENT_SOURCE_DIR}/fuzz/request_seeds)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(_check ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_simd_symbols.sh)
    add_test(NAME SimdObjectsHaveNoWeakFunctions COMMAND_EXPAND_LISTS
      COMMAND ${_check} $<FILTER:$<TARGET_OBJECTS:vindex>,INCLUDE,distance/avx|persist/crc32c_x86|persist/crc32c_arm>)
    # The check must be able to fail: the graph code is full of templates.
    add_test(NAME SimdSymbolCheckDetectsWeakFunctions COMMAND_EXPAND_LISTS
      COMMAND ${_check} $<FILTER:$<TARGET_OBJECTS:vindex>,INCLUDE,graph/hnsw>)
    set_tests_properties(SimdSymbolCheckDetectsWeakFunctions PROPERTIES
      PASS_REGULAR_EXPRESSION "defines weak functions")
  endif()
endif()
