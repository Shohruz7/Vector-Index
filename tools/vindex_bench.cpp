// Benchmark CLI: loads a dataset, runs a search configuration, writes a results JSON.
// M1: exact brute force. M3 adds the HNSW build + ef sweep (same results schema).
#include <exception>
#include <iostream>
#include <span>
#include <string_view>
#include <vector>

#include "bench_args.hpp"
#include "bench_env.hpp"
#include "bench_run.hpp"
#include "vindex/error.hpp"

int main(int argc, char** argv) {
  try {
    const std::span<char*> raw(argv, static_cast<std::size_t>(argc));
    const std::vector<std::string_view> args(raw.begin() + 1, raw.end());
    const vindex::bench::BenchArgs a = vindex::bench::parse_args(args);
    if (a.help) {
      std::cout << vindex::bench::usage();
      return 0;
    }
    const nlohmann::json env = vindex::bench::collect_env();
    const nlohmann::json doc = vindex::bench::run_bruteforce(a, env);
    const auto path = vindex::bench::write_results(
        doc, a.out ? *a.out : vindex::bench::default_output_path(a, env));

    const auto& point = doc["points"][0];
    std::cout << doc["name"].get<std::string>() << ": recall@" << a.k << " " << point["recall_at_k"]
              << ", QPS median " << point["qps"]["median"];
    if (!point["latency_us"].is_null()) {
      std::cout << ", latency p50 " << point["latency_us"]["p50"] << " us, p99 "
                << point["latency_us"]["p99"] << " us";
    }
    std::cout << "\ncpu: " << env["cpu_model"].get<std::string>() << "\nwrote " << path.string()
              << '\n';
    return 0;
  } catch (const vindex::InvalidArgument& e) {
    std::cerr << "vindex-bench: " << e.what() << "\n\n" << vindex::bench::usage();
    return 2;
  } catch (const std::exception& e) {
    std::cerr << "vindex-bench: error: " << e.what() << '\n';
    return 1;
  }
}
