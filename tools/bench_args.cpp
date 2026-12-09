#include "bench_args.hpp"

#include <format>
#include <limits>

#include "vindex/error.hpp"

namespace vindex::bench {

namespace {

constexpr std::size_t max_threads = 1024;  // one std::jthread each; guards against typos

std::size_t parse_count(std::string_view flag, std::string_view value, std::size_t min) {
  // Digits only: rejects signs ("-1" would wrap with stoull), whitespace and trailing junk.
  constexpr std::size_t max = std::numeric_limits<std::size_t>::max();
  std::size_t out = 0;
  for (const char c : value) {
    if (c < '0' || c > '9') {
      out = max;
      break;
    }
    const auto digit = static_cast<std::size_t>(c - '0');
    if (out > (max - digit) / 10) {
      throw InvalidArgument(std::format("{}: value '{}' is too large", flag, value));
    }
    out = (out * 10) + digit;
  }
  if (value.empty() || out == max) {
    throw InvalidArgument(
        std::format("{}: expected a non-negative integer, got '{}'", flag, value));
  }
  if (out < min) {
    throw InvalidArgument(std::format("{}: must be >= {}, got {}", flag, min, out));
  }
  return out;
}

}  // namespace

std::string usage() {
  return "usage: vindex-bench --dataset {siftsmall,sift1m,glove100} [options]\n"
         "  --data-dir DIR      datasets directory (default: data)\n"
         "  --k N               neighbours per query (default: 10)\n"
         "  --threads N         worker threads, 1..1024 (default: 1)\n"
         "  --runs N            measured repetitions, median reported (default: 3)\n"
         "  --warmup N          unmeasured repetitions first (default: 1)\n"
         "  --max-queries N     use only the first N queries\n"
         "  --out FILE          results file (default: bench/results/<name>-<date>-<sha>.json)\n"
         "  --out-dir DIR       directory for the default results file (default: bench/results)\n";
}

BenchArgs parse_args(std::span<const std::string_view> args) {
  BenchArgs a;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string_view flag = args[i];
    if (flag == "-h" || flag == "--help") {
      a.help = true;
      return a;
    }
    if (i + 1 >= args.size()) {
      throw InvalidArgument(std::format("{}: missing value (or unknown flag)", flag));
    }
    const std::string_view value = args[++i];
    if (flag == "--dataset") {
      a.dataset = value;
    } else if (flag == "--data-dir") {
      a.data_dir = value;
    } else if (flag == "--k") {
      a.k = parse_count(flag, value, 1);
    } else if (flag == "--threads") {
      a.threads = parse_count(flag, value, 1);
      if (a.threads > max_threads) {
        throw InvalidArgument(std::format("--threads: at most {}, got {}", max_threads, a.threads));
      }
    } else if (flag == "--runs") {
      a.runs = parse_count(flag, value, 1);
    } else if (flag == "--warmup") {
      a.warmup = parse_count(flag, value, 0);
    } else if (flag == "--max-queries") {
      a.max_queries = parse_count(flag, value, 1);
    } else if (flag == "--out") {
      a.out = std::filesystem::path(value);
    } else if (flag == "--out-dir") {
      a.out_dir = value;
    } else {
      throw InvalidArgument(std::format("unknown flag '{}'", flag));
    }
  }
  if (a.dataset.empty()) {
    throw InvalidArgument("--dataset is required");
  }
  return a;
}

}  // namespace vindex::bench
