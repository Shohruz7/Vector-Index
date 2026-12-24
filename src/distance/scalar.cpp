// Scalar reference kernels.
//
// Each loop keeps 8 independent float accumulators. That does two things:
//  1. It bounds rounding error: each accumulator sums at most ceil(n/8) terms, so the worst case
//     relative error is about (n/8)·eps instead of n·eps (≈7.6e-6 at n = 1024, inside the 1e-5
//     property-test tolerance).
//  2. Without -ffast-math the compiler may not reorder a single float accumulator, so this is
//     what lets the optimiser vectorise. M5's SIMD kernels reduce the same way.
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>

#include "distance/distance.hpp"
#include "distance/kernels.hpp"

namespace vindex::distance {

namespace {

constexpr std::size_t lanes = 8;

float sum_lanes(const std::array<float, lanes>& acc) noexcept {
  return ((acc[0] + acc[1]) + (acc[2] + acc[3])) + ((acc[4] + acc[5]) + (acc[6] + acc[7]));
}

// SAFETY (both kernels): the caller passes two pointers to at least n readable floats (the public
// wrappers take them from equal-length spans); every index below is < n.
float scalar_l2_sq(const float* a, const float* b, std::size_t n) noexcept {
  const std::size_t body = n - (n % lanes);
  std::array<float, lanes> acc{};
  for (std::size_t i = 0; i < body; i += lanes) {
    for (std::size_t l = 0; l < lanes; ++l) {
      const float d = a[i + l] - b[i + l];
      acc[l] += d * d;
    }
  }
  for (std::size_t i = body; i < n; ++i) {
    const float d = a[i] - b[i];
    acc[i - body] += d * d;
  }
  return sum_lanes(acc);
}

float scalar_dot(const float* a, const float* b, std::size_t n) noexcept {
  const std::size_t body = n - (n % lanes);
  std::array<float, lanes> acc{};
  for (std::size_t i = 0; i < body; i += lanes) {
    for (std::size_t l = 0; l < lanes; ++l) {
      acc[l] += a[i + l] * b[i + l];
    }
  }
  for (std::size_t i = body; i < n; ++i) {
    acc[i - body] += a[i] * b[i];
  }
  return sum_lanes(acc);
}

// SAFETY (both int8 kernels): as above, with n readable codes per pointer. Integer sums are exact,
// so no lane trick is needed, and n <= max_i8_dims keeps them inside int32.
std::int32_t scalar_l2_sq_i8(const std::int8_t* a, const std::int8_t* b, std::size_t n) noexcept {
  std::int32_t sum = 0;
  for (std::size_t i = 0; i < n; ++i) {
    const std::int32_t d = std::int32_t{a[i]} - std::int32_t{b[i]};
    sum += d * d;
  }
  return sum;
}

std::int32_t scalar_dot_i8(const std::int8_t* a, const std::int8_t* b, std::size_t n) noexcept {
  std::int32_t sum = 0;
  for (std::size_t i = 0; i < n; ++i) {
    sum += std::int32_t{a[i]} * std::int32_t{b[i]};
  }
  return sum;
}

}  // namespace

const Kernels scalar_kernels{.name = "scalar",
                             .l2_sq = scalar_l2_sq,
                             .dot = scalar_dot,
                             .l2_sq_i8 = scalar_l2_sq_i8,
                             .dot_i8 = scalar_dot_i8};

void normalize(std::span<float> v) noexcept {
  // Accumulate the norm in double: normalisation runs once per vector, not in the hot loop.
  double sq = 0.0;
  for (const float x : v) {
    sq += static_cast<double>(x) * static_cast<double>(x);
  }
  if (sq == 0.0) {
    return;
  }
  const double inv = 1.0 / std::sqrt(sq);
  for (float& x : v) {
    x = static_cast<float>(static_cast<double>(x) * inv);
  }
}

float distance(Metric metric, std::span<const float> a, std::span<const float> b) noexcept {
  switch (metric) {
    case Metric::l2:
      return l2_sq(a, b);
    case Metric::inner_product:
      return -dot(a, b);
    case Metric::cosine:
      return 1.0F - dot(a, b);
  }
  assert(false && "unknown metric");
  return 0.0F;
}

}  // namespace vindex::distance
