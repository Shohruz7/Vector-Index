#pragma once

// Neighbour lists (ADR 0001).
// Layer 0: one flat array of fixed blocks [count: u32][M0 x u32], indexed by id and pre-allocated
// for the full capacity, so finding a node's list is arithmetic with no pointer chase.
// Upper layers (about 1/M of the nodes each): per-node vectors, allocated only for level >= 1.

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace vindex::graph {

class FlatLinkStore {
 public:
  FlatLinkStore(std::size_t capacity, std::size_t m, std::size_t m0)
      : m_(m), m0_(m0), block_(1 + m0), layer0_(capacity * (1 + m0), 0U), upper_(capacity) {}

  /// Registers a node with links on levels 0..level (all lists start empty).
  void add_node(std::uint32_t id, std::size_t level) {
    assert(id < upper_.size());
    upper_[id].assign(level, {});
  }

  [[nodiscard]] std::size_t max_degree(std::size_t level) const noexcept {
    return level == 0 ? m0_ : m_;
  }

  [[nodiscard]] std::span<const std::uint32_t> neighbors(std::uint32_t id,
                                                         std::size_t level) const {
    if (level == 0) {
      const std::span<const std::uint32_t> block = block_of(id);
      return block.subspan(1, block[0]);
    }
    assert(level <= upper_[id].size());
    return upper_[id][level - 1];
  }

  /// Replaces id's list on `level`. Precondition: ids.size() <= max_degree(level).
  void set_neighbors(std::uint32_t id, std::size_t level, std::span<const std::uint32_t> ids) {
    assert(ids.size() <= max_degree(level));
    if (level == 0) {
      const std::span<std::uint32_t> block = block_of(id);
      block[0] = static_cast<std::uint32_t>(ids.size());
      std::ranges::copy(ids, block.subspan(1).begin());
      return;
    }
    assert(level <= upper_[id].size());
    upper_[id][level - 1].assign(ids.begin(), ids.end());
  }

 private:
  [[nodiscard]] std::span<const std::uint32_t> block_of(std::uint32_t id) const {
    return std::span<const std::uint32_t>(layer0_).subspan(id * block_, block_);
  }
  [[nodiscard]] std::span<std::uint32_t> block_of(std::uint32_t id) {
    return std::span<std::uint32_t>(layer0_).subspan(id * block_, block_);
  }

  std::size_t m_;
  std::size_t m0_;
  std::size_t block_;                                           // 1 + M0 words per node
  std::vector<std::uint32_t> layer0_;                           // capacity x block_
  std::vector<std::vector<std::vector<std::uint32_t>>> upper_;  // [id][level - 1]
};

}  // namespace vindex::graph
