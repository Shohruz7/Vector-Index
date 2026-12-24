// Micro-benchmarks: every kernel this CPU can run, called directly, plus the public functions
// ("dispatched"), at the dims of SPEC §6.2. Dispatch overhead = dispatched - the active kernel.
//
// The query is compared with 16 rows in turn, small enough to stay in the L1/L2 cache: this
// measures the kernels, not memory.
#include <benchmark/benchmark.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "bench_env.hpp"
#include "distance/distance.hpp"
#include "distance/kernels.hpp"

namespace {

namespace dist = vindex::distance;

constexpr std::size_t rows = 16;

template <class T, class Distance>
void run(benchmark::State& state, Distance distance) {
  const auto dims = static_cast<std::size_t>(state.range(0));
  std::vector<T> query(dims);
  std::vector<T> base(dims * rows);
  for (std::size_t i = 0; i < query.size(); ++i) {
    query[i] = static_cast<T>(i % 97);
  }
  for (std::size_t i = 0; i < base.size(); ++i) {
    base[i] = static_cast<T>((i * 7) % 101);
  }
  std::size_t row = 0;
  for (auto _ : state) {
    benchmark::DoNotOptimize(
        distance(std::span<const T>(query), std::span(base).subspan(row * dims, dims)));
    row = (row + 1) % rows;
  }
}

template <class T = float, class Distance>
void add(const std::string& name, Distance distance) {
  auto* b = benchmark::RegisterBenchmark(
      name, [distance](benchmark::State& state) { run<T>(state, distance); });
  for (const std::int64_t dims : {96, 100, 128, 384, 768, 1536}) {
    b->Arg(dims);
  }
}

void add_kernel(const char* function, const char* name, dist::KernelFn kernel) {
  add(std::string(function) + "/" + name,
      [kernel](auto a, auto b) { return kernel(a.data(), b.data(), a.size()); });
}

void add_kernel_i8(const char* function, const char* name, dist::KernelI8Fn kernel) {
  add<std::int8_t>(std::string(function) + "/" + name,
                   [kernel](auto a, auto b) { return kernel(a.data(), b.data(), a.size()); });
}

}  // namespace

int main(int argc, char** argv) {
  benchmark::Initialize(&argc, argv);
  if (benchmark::ReportUnrecognizedArguments(argc, argv)) {
    return 1;
  }
  for (const auto target :
       {dist::Target::scalar, dist::Target::neon, dist::Target::avx2, dist::Target::avx512}) {
    if (const dist::Kernels* k = dist::kernels_for(target)) {
      add_kernel("l2_sq", k->name, k->l2_sq);
      add_kernel("dot", k->name, k->dot);
      add_kernel_i8("l2_sq_i8", k->name, k->l2_sq_i8);
      add_kernel_i8("dot_i8", k->name, k->dot_i8);
    }
  }
  add("l2_sq/dispatched", [](auto a, auto b) { return dist::l2_sq(a, b); });
  add("dot/dispatched", [](auto a, auto b) { return dist::dot(a, b); });
  benchmark::AddCustomContext("distance_kernel", dist::active_kernel());
  benchmark::AddCustomContext("pinning", vindex::bench::apply_qos_and_describe_pinning());
  const auto env = vindex::bench::collect_env();
  benchmark::AddCustomContext("compiler", env.at("compiler").get<std::string>());
  benchmark::AddCustomContext("build_type", env.at("build_type").get<std::string>());
  benchmark::AddCustomContext("sanitizers", env.at("sanitizers").get<std::string>());
  benchmark::RunSpecifiedBenchmarks();
  return 0;
}
