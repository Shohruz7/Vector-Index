#include "bench_args.hpp"

#include <algorithm>
#include <cmath>
#include <exception>
#include <format>
#include <limits>
#include <string>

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

// "10,16,24": every element a count >= min. Rejects empty elements and an empty list.
std::vector<std::size_t> parse_list(std::string_view flag, std::string_view value,
                                    std::size_t min) {
  std::vector<std::size_t> out;
  std::size_t start = 0;
  while (true) {
    const std::size_t comma = value.find(',', start);
    const std::string_view item = value.substr(
        start, comma == std::string_view::npos ? std::string_view::npos : comma - start);
    out.push_back(parse_count(flag, item, min));
    if (comma == std::string_view::npos) {
      break;
    }
    start = comma + 1;
  }
  return out;
}

// A finite decimal >= min (and > min when strict).
double parse_real(std::string_view flag, std::string_view value, double min, bool strict) {
  // Plain decimal only: no sign, no whitespace, no hex or exponent forms.
  const bool plain =
      !value.empty() && value.find_first_not_of("0123456789.") == std::string_view::npos;
  double out = 0.0;
  std::size_t used = 0;
  try {
    out = plain ? std::stod(std::string(value), &used) : 0.0;
  } catch (const std::exception&) {
    used = 0;
  }
  if (!plain || used != value.size() || !std::isfinite(out)) {
    throw InvalidArgument(std::format("{}: expected a number, got '{}'", flag, value));
  }
  if (out < min || (strict && out == min)) {
    throw InvalidArgument(
        std::format("{}: must be {} {}, got {}", flag, strict ? ">" : ">=", min, value));
  }
  return out;
}

void check_hnsw(const BenchArgs& a) {
  if (a.threads != 1) {
    throw InvalidArgument(std::format(
        "--threads: --algorithm hnsw is single-threaded (search is not concurrent-safe until "
        "M6), got {}",
        a.threads));
  }
  if (a.m < 2) {
    throw InvalidArgument(std::format("--m: must be >= 2, got {}", a.m));
  }
  for (auto it = a.rerank_k.begin(); it != a.rerank_k.end(); ++it) {
    if (*it != 0 && *it < a.k) {
      throw InvalidArgument(
          std::format("--rerank-k: every value must be 0 or >= --k ({}), got {}", a.k, *it));
    }
    if (std::find(a.rerank_k.begin(), it, *it) != it) {
      throw InvalidArgument(std::format("--rerank-k: {} is listed twice", *it));
    }
  }
  for (const std::size_t ef : a.ef_search) {
    if (ef < a.k) {
      throw InvalidArgument(
          std::format("--ef-search: every ef must be >= --k ({}), got {}", a.k, ef));
    }
  }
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
         "  --out-dir DIR       directory for the default results file (default: bench/results)\n"
         "  --algorithm A       bruteforce (default) or hnsw\n"
         "hnsw only (single-threaded search; writes a schema v2 run document):\n"
         "  --m N               links per node on upper layers (default: 16)\n"
         "  --ef-construction N candidate list size while building (default: 200)\n"
         "  --ef-search LIST    comma-separated ef values, each >= --k\n"
         "                      (default: 10,16,24,32,48,64,96,128,192,256,400)\n"
         "  --seed N            level generator seed (default: 100)\n"
         "  --build-threads N   threads for the build (default: 1; links=nested needs 1)\n"
         "  --min-sample-seconds S  repeat the query set until a QPS sample lasts >= S (default: "
         "0)\n"
         "  --spread-threshold F    resample a point whose QPS spread exceeds F (default: 0.10)\n"
         "  --max-reruns N      resamples before a point is marked unstable (default: 2)\n"
         "  --ids-dir DIR       write each point's result ids to DIR/ids_ef<ef>.npy\n"
         "  --variant SPEC      M4 ablation, e.g. links=nested or prefetch=all (keys links,\n"
         "                      visited, prefetch; default links=flat,visited=generation,\n"
         "                      prefetch=off)\n"
         "  --quant Q           none (default) or int8: after the f32 sweep, quantize() and\n"
         "                      sweep every ef again for each --rerank-k\n"
         "  --rerank-k LIST     int8 only; comma-separated, each 0 or >= --k (default: 0)\n"
         "  --save-index DIR    save the built index to DIR/f32.vidx, and after --quant int8 also\n"
         "                      to DIR/int8.vidx\n"
         "  --open-index FILE   open a saved index instead of building one, and time that and the\n"
         "                      first 1,000 queries (first --ef-search and --rerank-k value).\n"
         "                      The sweep follows. Not with flags that describe a build\n"
         "  --open-mode M       load (default) or mmap\n";
}

BenchArgs parse_args(std::span<const std::string_view> args) {
  BenchArgs a;
  std::string_view hnsw_only_flag;  // the first one seen, to reject it with --algorithm bruteforce
  bool rerank_given = false;
  bool mode_given = false;
  std::string_view build_flag;  // the first one seen, to reject it with --open-index
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string_view flag = args[i];
    if (flag == "--m" || flag == "--ef-construction" || flag == "--ef-search" || flag == "--seed" ||
        flag == "--min-sample-seconds" || flag == "--spread-threshold" || flag == "--max-reruns" ||
        flag == "--ids-dir" || flag == "--variant" || flag == "--build-threads" ||
        flag == "--quant" || flag == "--rerank-k" || flag == "--save-index" ||
        flag == "--open-index" || flag == "--open-mode") {
      hnsw_only_flag = hnsw_only_flag.empty() ? flag : hnsw_only_flag;
    }
    if (flag == "--m" || flag == "--ef-construction" || flag == "--seed" ||
        flag == "--build-threads" || flag == "--variant" || flag == "--quant" ||
        flag == "--save-index") {
      build_flag = build_flag.empty() ? flag : build_flag;
    }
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
    } else if (flag == "--threads" || flag == "--build-threads") {
      std::size_t& threads = flag == "--threads" ? a.threads : a.build_threads;
      threads = parse_count(flag, value, 1);
      if (threads > max_threads) {
        throw InvalidArgument(std::format("{}: at most {}, got {}", flag, max_threads, threads));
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
    } else if (flag == "--algorithm") {
      if (value != "bruteforce" && value != "hnsw") {
        throw InvalidArgument(
            std::format("--algorithm: expected bruteforce or hnsw, got '{}'", value));
      }
      a.algorithm = value;
    } else if (flag == "--m") {
      a.m = parse_count(flag, value, 2);
    } else if (flag == "--ef-construction") {
      a.ef_construction = parse_count(flag, value, 1);
    } else if (flag == "--ef-search") {
      a.ef_search = parse_list(flag, value, 1);
    } else if (flag == "--seed") {
      a.seed = parse_count(flag, value, 0);
    } else if (flag == "--min-sample-seconds") {
      a.min_sample_seconds = parse_real(flag, value, 0.0, false);
    } else if (flag == "--spread-threshold") {
      a.spread_threshold = parse_real(flag, value, 0.0, true);
    } else if (flag == "--max-reruns") {
      a.max_reruns = parse_count(flag, value, 0);
    } else if (flag == "--ids-dir") {
      a.ids_dir = std::filesystem::path(value);
    } else if (flag == "--variant") {
      a.variant = parse_variant(value);
    } else if (flag == "--quant") {
      if (value != "none" && value != "int8") {
        throw InvalidArgument(std::format("--quant: expected none or int8, got '{}'", value));
      }
      a.quant = value;
    } else if (flag == "--rerank-k") {
      a.rerank_k = parse_list(flag, value, 0);
      rerank_given = true;
    } else if (flag == "--save-index") {
      a.save_index = std::filesystem::path(value);
    } else if (flag == "--open-index") {
      a.open_index = std::filesystem::path(value);
    } else if (flag == "--open-mode") {
      if (value != "load" && value != "mmap") {
        throw InvalidArgument(std::format("--open-mode: expected load or mmap, got '{}'", value));
      }
      a.open_mode = value;
      mode_given = true;
    } else {
      throw InvalidArgument(std::format("unknown flag '{}'", flag));
    }
  }
  if (a.dataset.empty()) {
    throw InvalidArgument("--dataset is required");
  }
  if (rerank_given && a.quant != "int8" && !a.open_index) {
    throw InvalidArgument("--rerank-k needs --quant int8 or --open-index");
  }
  if (mode_given && !a.open_index) {
    throw InvalidArgument("--open-mode needs --open-index");
  }
  if (a.open_index && !build_flag.empty()) {
    throw InvalidArgument(
        std::format("{}: not with --open-index, which builds nothing", build_flag));
  }
  if (a.save_index && a.variant != Variant{}) {
    throw InvalidArgument("--save-index: only the default --variant can be saved");
  }
  if (a.algorithm == "hnsw") {
    check_hnsw(a);
  } else if (!hnsw_only_flag.empty()) {
    throw InvalidArgument(std::format(
        "{} only applies to --algorithm hnsw (brute force would ignore it)", hnsw_only_flag));
  }
  return a;
}

}  // namespace vindex::bench
