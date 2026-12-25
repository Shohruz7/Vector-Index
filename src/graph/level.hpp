#pragma once

// HNSW level generation (SPEC §4): level = floor(-ln(U) · mL), U uniform on (0, 1].

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>

namespace vindex::graph {

class LevelGenerator {
 public:
  LevelGenerator(std::uint64_t seed, double ml) : rng_(seed), ml_(ml) {}

  /// Next level. U is built from the top 53 bits of mt19937_64 (whose output sequence the
  /// standard fixes), not std::uniform_real_distribution (implementation-defined), so the same
  /// seed builds the same graph with libc++ and libstdc++.
  [[nodiscard]] std::size_t next() {
    constexpr double two_pow_minus_53 = 1.0 / 9007199254740992.0;
    const double u = static_cast<double>((rng_() >> 11U) + 1U) * two_pow_minus_53;  // (0, 1]
    return static_cast<std::size_t>(std::floor(-std::log(u) * ml_));
  }

  /// Leaves the generator as if next() had been called n times.
  void skip(std::uint64_t n) { rng_.discard(n); }

 private:
  std::mt19937_64 rng_;
  double ml_;
};

}  // namespace vindex::graph
