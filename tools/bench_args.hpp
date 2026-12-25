#pragma once

// Command-line arguments of vindex-bench.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "bench_variant.hpp"

namespace vindex::bench {

struct BenchArgs {
  std::string dataset;                       // siftsmall | sift1m | glove100 (required)
  std::filesystem::path data_dir = "data";   // where `make data` put the datasets
  std::size_t k = 10;                        // neighbours per query
  std::size_t threads = 1;                   // worker threads (1 = the single-thread headline)
  std::size_t runs = 3;                      // measured repetitions (median is reported)
  std::size_t warmup = 1;                    // unmeasured repetitions first
  std::optional<std::size_t> max_queries;    // use only the first N queries
  std::optional<std::filesystem::path> out;  // explicit output file
  std::filesystem::path out_dir = "bench/results";
  bool help = false;

  // --algorithm hnsw (M3): build once, then sweep ef_search. Searches are single-threaded.
  std::string algorithm = "bruteforce";  // bruteforce | hnsw
  std::size_t m = 16;
  std::size_t ef_construction = 200;
  std::vector<std::size_t> ef_search{10, 16, 24, 32, 48, 64, 96, 128, 192, 256, 400};  // SPEC §12.1
  std::uint64_t seed = 100;
  std::size_t build_threads = 1;    // add_batch threads (M6); > 1 builds a different graph each run
  double min_sample_seconds = 0.0;  // each QPS sample repeats the query set until >= this
  double spread_threshold = 0.10;   // (max - min) / median above this -> resample the point
  std::size_t max_reruns = 2;       // then the point is kept and marked unstable
  std::optional<std::filesystem::path> ids_dir;  // writes ids_ef<ef>.npy (uint64) per point
  std::string quant = "none";            // none | int8 (M7): also quantize() and sweep again
  std::vector<std::size_t> rerank_k{0};  // int8 only: each 0 (no re-rank) or >= k
  std::optional<std::filesystem::path> save_index;  // M8: directory for f32.vidx (and int8.vidx)
  std::optional<std::filesystem::path> open_index;  // M8: open this file instead of building
  std::string open_mode = "load";                   // load | mmap: Index::load or open_mmap
  Variant variant;  // M4 ablations: link store, visited set, prefetch (default: as Index)
};

/// Parses arguments (without argv[0]). Throws vindex::InvalidArgument with a message naming the
/// offending flag on unknown flags, missing values, malformed numbers, threads/k/runs == 0, a
/// missing --dataset, an unknown --algorithm, or (for hnsw) threads > 1, m < 2, an empty or
/// zero ef list, an ef below k, --rerank-k without --quant int8 or --open-index, or a re-rank depth
/// that is repeated or between 1 and k - 1. With --open-index the file fixes how the index was
/// built, so the flags that say so are rejected too.
[[nodiscard]] BenchArgs parse_args(std::span<const std::string_view> args);

[[nodiscard]] std::string usage();

}  // namespace vindex::bench
