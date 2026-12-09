#pragma once

#include <cstdint>
#include <string_view>

namespace vindex {

/// Distance metric. Every distance is "smaller is closer" (SPEC §4):
/// - l2:            squared Euclidean distance (no sqrt)
/// - inner_product: negated dot product
/// - cosine:        1 - dot product of the L2-normalised vectors
enum class Metric : std::uint8_t { l2, inner_product, cosine };

/// "l2", "ip" or "cosine".
[[nodiscard]] std::string_view to_string(Metric metric) noexcept;

/// Parses "l2", "ip"/"inner_product" or "cosine"/"angular". Throws InvalidArgument otherwise.
[[nodiscard]] Metric parse_metric(std::string_view name);

}  // namespace vindex
