#pragma once

// How a filtered search picks its strategy (ADR 0006).

#include <cstddef>
#include <cstdint>
#include <span>

#include "graph/policies.hpp"

namespace vindex::filter {

/// `automatic` is what the public API uses; the others are for tests. A forced traversal has no
/// budget.
enum class Strategy : std::uint8_t { automatic, scan, traverse };

/// Whether to compute the distance to every match instead of walking the graph. `n` counts removed
/// vectors too, because a walk crosses them. In floating point, since a huge ef would overflow.
[[nodiscard]] constexpr bool scan_first(std::size_t matches, std::size_t ef,
                                        std::size_t n) noexcept {
  const auto m = static_cast<double>(matches);
  return m * m <= 12.0 * static_cast<double>(ef) * static_cast<double>(n);
}

/// Accepts the ids in a bitmap, and stops the search after `limit` distances on layer 0.
struct MatchesWithin {
  std::span<const std::uint64_t> bits;
  std::size_t limit;
  std::size_t* used;

  bool operator()(std::uint32_t id) const noexcept {
    return (bits[id / 64] >> (id % 64) & 1U) != 0;
  }
  [[nodiscard]] bool spend() const noexcept { return ++*used <= limit; }
};
static_assert(graph::AcceptPolicy<MatchesWithin> && graph::BudgetPolicy<MatchesWithin>);

}  // namespace vindex::filter
