#pragma once

// Scalar distance kernels (internal). SIMD kernels (M5) must match these within the tolerances
// stated in tests/distance_property_test.cpp.

#include <span>

#include "vindex/metric.hpp"

namespace vindex::distance {

/// Name of the kernel set the distances below run on: "scalar" until M5 adds runtime dispatch
/// (then "avx2", "avx512" or "neon"). Recorded in benchmark results (ADR 0010).
[[nodiscard]] const char* active_kernel() noexcept;

/// Squared L2 distance. Precondition (asserted): a.size() == b.size().
[[nodiscard]] float l2_sq(std::span<const float> a, std::span<const float> b) noexcept;

/// Dot product. Precondition (asserted): a.size() == b.size().
[[nodiscard]] float dot(std::span<const float> a, std::span<const float> b) noexcept;

/// Scales v to unit L2 norm in place. A zero vector is left unchanged (no NaN).
void normalize(std::span<float> v) noexcept;

/// Distance under `metric`, smaller is closer. For Metric::cosine both inputs must already be
/// normalised (cosine is computed as 1 - dot).
[[nodiscard]] float distance(Metric metric, std::span<const float> a,
                             std::span<const float> b) noexcept;

}  // namespace vindex::distance
