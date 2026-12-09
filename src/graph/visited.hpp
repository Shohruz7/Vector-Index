#pragma once

// Visited set for graph traversal (ADR 0001): a generation-stamped array.
// "Visited" means stamp[id] == epoch. reset() is ++epoch (O(1)); the stamps are cleared only when
// the 32-bit epoch wraps, about once per 4 billion queries.

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace vindex::graph {

class GenerationVisited {
 public:
  explicit GenerationVisited(std::size_t capacity = 0) : stamp_(capacity, 0) {}

  void resize(std::size_t capacity) { stamp_.resize(capacity, 0); }

  /// Starts a new traversal: forgets every visited id.
  void reset() noexcept {
    if (++epoch_ == 0) {  // wrapped: stale stamps could now collide with future epochs
      std::ranges::fill(stamp_, 0U);
      epoch_ = 1;
    }
  }

  /// Marks id visited. Returns true if it was not visited before in this traversal.
  bool insert(std::uint32_t id) noexcept {
    assert(id < stamp_.size());
    if (stamp_[id] == epoch_) {
      return false;
    }
    stamp_[id] = epoch_;
    return true;
  }

  [[nodiscard]] bool contains(std::uint32_t id) const noexcept {
    assert(id < stamp_.size());
    return stamp_[id] == epoch_;
  }

  /// Test hook: jump the epoch (e.g. next to the wrap-around).
  void set_epoch_for_testing(std::uint32_t epoch) noexcept { epoch_ = epoch; }

 private:
  std::vector<std::uint32_t> stamp_;  // 0 = never visited; epochs start at 1
  std::uint32_t epoch_ = 1;
};

}  // namespace vindex::graph
