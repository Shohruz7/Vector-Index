// Fixed workload for the callgrind gate (bench/perf_gate.py): builds an index over siftsmall and
// runs every query once. No timing loops, so the instruction count is repeatable. callgrind counts
// only Index::add_batch or Index::search. Prints the distance kernel in use.
#include <exception>
#include <filesystem>
#include <iostream>
#include <span>

#include "distance/distance.hpp"
#include "vindex/data.hpp"
#include "vindex/index.hpp"

int main(int argc, char** argv) {
  try {
    const std::span<char*> args(argv, static_cast<std::size_t>(argc));
    if (args.size() != 2) {
      std::cerr << "usage: vindex-perf-driver <siftsmall directory>\n";
      return 2;
    }
    const std::filesystem::path dir = args[1];
    const auto base = vindex::load_fvecs(dir / "siftsmall_base.fvecs", 128);
    const auto queries = vindex::load_fvecs(dir / "siftsmall_query.fvecs", 128);
    vindex::Index index(vindex::IndexParams{
        .dims = 128, .m = 16, .ef_construction = 200, .capacity = base.rows(), .seed = 100});
    index.add_batch(base);
    std::size_t found = 0;
    for (std::size_t q = 0; q < queries.rows(); ++q) {
      found += index.search(queries.row(q), 10, 64).size();
    }
    if (found != queries.rows() * 10) {
      std::cerr << "vindex-perf-driver: searches returned " << found << " results\n";
      return 1;
    }
    std::cout << "kernel=" << vindex::distance::active_kernel() << '\n';
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "vindex-perf-driver: error: " << e.what() << '\n';
    return 1;
  }
}
