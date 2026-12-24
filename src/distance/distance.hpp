#pragma once

// Distances (internal). They run on the fastest kernels the CPU supports (kernels.hpp, ADR 0002);
// every kernel matches scalar within the tolerances stated in tests/distance_property_test.cpp.

#include <cstdint>
#include <span>

#include "vindex/metric.hpp"

namespace vindex::distance {

/// Name of the kernels in use: "scalar", "neon", "avx2" or "avx512". Chosen once per process;
/// VINDEX_FORCE_SCALAR=1 forces scalar, and VINDEX_KERNEL=<name> picks one the CPU supports (any
/// other value is ignored). Recorded in benchmark results (ADR 0010).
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

// The same for int8 codes (ADR 0004). Preconditions (asserted): equal sizes, at most
// distance::max_i8_dims (kernels.hpp); every code is in [-127, 127].
[[nodiscard]] std::int32_t l2_sq(std::span<const std::int8_t> a,
                                 std::span<const std::int8_t> b) noexcept;
[[nodiscard]] std::int32_t dot(std::span<const std::int8_t> a,
                               std::span<const std::int8_t> b) noexcept;

/// Distance between codes, smaller is closer, in code units: l2_sq for L2, -dot for inner product
/// and cosine. quant::ScalarQuantizer::to_metric converts it to a real distance.
[[nodiscard]] float distance(Metric metric, std::span<const std::int8_t> a,
                             std::span<const std::int8_t> b) noexcept;

}  // namespace vindex::distance
