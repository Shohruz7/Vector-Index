#pragma once

// Neighbour lists (ADR 0001). Both stores satisfy the LinkStore concept and are exact
// equivalents; they differ only in memory layout.
//
// FlatLinkStore (default). Layer 0: one flat array of fixed blocks [count: u32][M0 x u32], indexed
// by id and pre-allocated for the full capacity, so finding a node's list is arithmetic with no
// pointer chase. Upper layers (about 1/M of the nodes): lists only for nodes with level >= 1, in a
// dense side table reached through a per-node u32 slot (so level-0 nodes pay 4 B, not a vector
// header).

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <utility>
#include <vector>

namespace vindex::graph {

// Block offsets are id * (1 + M0) with id < 2^32 and M0 < 2^31: needs a 64-bit size_t.
static_assert(sizeof(std::size_t) == 8, "vindex requires a 64-bit size_t");

class FlatLinkStore {
 public:
  FlatLinkStore(std::size_t capacity, std::size_t m, std::size_t m0)
      : m_(m),
        m0_(m0),
        block_(1 + m0),
        layer0_(capacity * (1 + m0), 0U),
        upper_slot_(capacity, no_slot) {}

  /// Registers node id with empty lists on levels 0..level and none above. May allocate (and
  /// throw); calling it again for the same id (after a failed insert) resets that node's lists.
  void add_node(std::uint32_t id, std::size_t level) {
    assert(id < upper_slot_.size());
    layer0_[id * block_] = 0;
    if (level == 0) {
      if (upper_slot_[id] != no_slot) {
        upper_[upper_slot_[id]].clear();  // re-added after a failed insert at a higher level
      }
      return;
    }
    if (upper_slot_[id] == no_slot) {
      upper_.emplace_back();
      upper_slot_[id] = static_cast<std::uint32_t>(upper_.size() - 1);
    }
    upper_[upper_slot_[id]].assign(level, {});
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
    return upper_list(id, level);
  }

  /// Replaces id's list on `level` (node already added at that level). Does not allocate and
  /// cannot throw: this is the commit step of an insert. Precondition: list.size() <= max_degree.
  void replace_neighbors(std::uint32_t id, std::size_t level,
                         std::vector<std::uint32_t>&& list) noexcept {
    assert(list.size() <= max_degree(level));
    if (level == 0) {
      const std::span<std::uint32_t> block = block_of(id);
      block[0] = static_cast<std::uint32_t>(list.size());
      std::ranges::copy(list, block.subspan(1).begin());
      return;
    }
    upper_list(id, level) = std::move(list);
  }

  /// Copying convenience for tests and setup (may allocate on upper layers).
  void set_neighbors(std::uint32_t id, std::size_t level, std::span<const std::uint32_t> ids) {
    replace_neighbors(id, level, std::vector<std::uint32_t>(ids.begin(), ids.end()));
  }

  /// Heap bytes held: the layer-0 block array (paid for the full capacity up front), the slot
  /// table, and every upper-layer vector's allocated capacity. Allocator overhead not included.
  [[nodiscard]] std::size_t memory_bytes() const noexcept {
    using List = std::vector<std::uint32_t>;
    std::size_t bytes = ((layer0_.capacity() + upper_slot_.capacity()) * sizeof(std::uint32_t)) +
                        (upper_.capacity() * sizeof(std::vector<List>));
    for (const auto& levels : upper_) {
      bytes += levels.capacity() * sizeof(List);
      for (const List& list : levels) {
        bytes += list.capacity() * sizeof(std::uint32_t);
      }
    }
    return bytes;
  }

 private:
  static constexpr std::uint32_t no_slot = std::numeric_limits<std::uint32_t>::max();

  [[nodiscard]] std::span<const std::uint32_t> block_of(std::uint32_t id) const {
    return std::span<const std::uint32_t>(layer0_).subspan(id * block_, block_);
  }
  [[nodiscard]] std::span<std::uint32_t> block_of(std::uint32_t id) {
    return std::span<std::uint32_t>(layer0_).subspan(id * block_, block_);
  }
  [[nodiscard]] const std::vector<std::uint32_t>& upper_list(std::uint32_t id,
                                                             std::size_t level) const {
    assert(upper_slot_[id] != no_slot && level <= upper_[upper_slot_[id]].size());
    return upper_[upper_slot_[id]][level - 1];
  }
  [[nodiscard]] std::vector<std::uint32_t>& upper_list(std::uint32_t id, std::size_t level) {
    assert(upper_slot_[id] != no_slot && level <= upper_[upper_slot_[id]].size());
    return upper_[upper_slot_[id]][level - 1];
  }

  std::size_t m_;
  std::size_t m0_;
  std::size_t block_;                                           // 1 + M0 words per node
  std::vector<std::uint32_t> layer0_;                           // capacity x block_
  std::vector<std::uint32_t> upper_slot_;                       // id -> index into upper_
  std::vector<std::vector<std::vector<std::uint32_t>>> upper_;  // [slot][level - 1]
};

/// The straightforward layout, kept as the M4 "before" row: one growable vector per node per
/// level, layer 0 included. Each list is its own heap allocation.
class NestedLinkStore {
 public:
  NestedLinkStore(std::size_t capacity, std::size_t m, std::size_t m0)
      : m_(m), m0_(m0), lists_(capacity) {}

  void add_node(std::uint32_t id, std::size_t level) {
    assert(id < lists_.size());
    lists_[id].assign(level + 1, {});
  }

  [[nodiscard]] std::size_t max_degree(std::size_t level) const noexcept {
    return level == 0 ? m0_ : m_;
  }

  [[nodiscard]] std::span<const std::uint32_t> neighbors(std::uint32_t id,
                                                         std::size_t level) const {
    assert(level < lists_[id].size());
    return lists_[id][level];
  }

  void replace_neighbors(std::uint32_t id, std::size_t level,
                         std::vector<std::uint32_t>&& list) noexcept {
    assert(list.size() <= max_degree(level) && level < lists_[id].size());
    lists_[id][level] = std::move(list);
  }

  void set_neighbors(std::uint32_t id, std::size_t level, std::span<const std::uint32_t> ids) {
    replace_neighbors(id, level, std::vector<std::uint32_t>(ids.begin(), ids.end()));
  }

  /// Heap bytes held: the per-node tables and every list's allocated capacity (each list is its
  /// own allocation). Allocator overhead not included.
  [[nodiscard]] std::size_t memory_bytes() const noexcept {
    using List = std::vector<std::uint32_t>;
    std::size_t bytes = lists_.capacity() * sizeof(std::vector<List>);
    for (const auto& levels : lists_) {
      bytes += levels.capacity() * sizeof(List);
      for (const List& list : levels) {
        bytes += list.capacity() * sizeof(std::uint32_t);
      }
    }
    return bytes;
  }

 private:
  std::size_t m_;
  std::size_t m0_;
  std::vector<std::vector<std::vector<std::uint32_t>>> lists_;  // [id][level]
};

}  // namespace vindex::graph
