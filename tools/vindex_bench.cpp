// Benchmark CLI: load a dataset, build, sweep ef, write results JSON.
// Scaffold only; M1 adds brute force, M3 adds the HNSW sweep.
#include <iostream>

#include "vindex/version.hpp"

int main() {
  std::cout << "vindex-bench " << vindex::version() << " (scaffold; see docs/tasks/M1.md)\n";
  return 0;
}
