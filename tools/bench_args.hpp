#pragma once

// Command-line arguments of vindex-bench.

#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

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
};

/// Parses arguments (without argv[0]). Throws vindex::InvalidArgument with a message naming the
/// offending flag on unknown flags, missing values, malformed numbers, threads/k/runs == 0, or a
/// missing --dataset.
[[nodiscard]] BenchArgs parse_args(std::span<const std::string_view> args);

[[nodiscard]] std::string usage();

}  // namespace vindex::bench
