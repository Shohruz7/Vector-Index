#pragma once

// The two policy interfaces of HnswGraph (ADR 0001): where neighbour lists live, and how a
// traversal remembers visited nodes. Defaults: FlatLinkStore + GenerationVisited. The other
// implementations exist for the M4 ablations and must give identical results
// (tests/hnsw_variants_test.cpp).
//
// The concepts require exactly the operations HnswGraph uses, nothing more, so every required
// operation has one meaning across implementations. Extra members (contains, set_neighbors) are
// test conveniences.

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace vindex::graph {

template <class S>
concept LinkStore =
    std::constructible_from<S, std::size_t, std::size_t, std::size_t> &&  // (capacity, M, M0)
    requires(S s, const S cs, std::uint32_t id, std::size_t level,
             std::vector<std::uint32_t>&& list) {
      s.add_node(id, level);  // may throw; resets id's lists on levels 0..level
      { cs.max_degree(level) } noexcept -> std::same_as<std::size_t>;
      { cs.neighbors(id, level) } -> std::same_as<std::span<const std::uint32_t>>;
      { s.replace_neighbors(id, level, std::move(list)) } noexcept;  // the insert's commit step
    };

template <class V>
concept VisitedSet = std::constructible_from<V, std::size_t> &&  // (capacity)
                     requires(V v, std::uint32_t id) {
                       { v.reset() } noexcept;                  // forget every visited id
                       { v.insert(id) } -> std::same_as<bool>;  // true if newly visited
                     };

}  // namespace vindex::graph
