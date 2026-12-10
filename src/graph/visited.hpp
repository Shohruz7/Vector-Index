#pragma once

// Visited sets for graph traversal (ADR 0001). All satisfy the VisitedSet concept and are exact
// equivalents; they differ only in cost.
//  - GenerationVisited (default): stamp array; reset is O(1).
//  - BitsetVisited (ablation): one bit per node; reset clears capacity / 64 words.
//  - UnorderedSetVisited (ablation): a hash set of visited ids; reset clears every bucket, so it
//    costs O(largest bucket count so far), not O(visited) (buckets never shrink).
// Capacity is fixed at construction (ids must be < capacity).

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <unordered_set>
#include <vector>

namespace vindex::graph {

/// "Visited" means stamp[id] == epoch. reset() is ++epoch (O(1)); the stamps are cleared only
/// when the 32-bit epoch wraps, about once per 4 billion traversals.
class GenerationVisited {
 public:
  explicit GenerationVisited(std::size_t capacity = 0) : stamp_(capacity, 0) {}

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

class BitsetVisited {
 public:
  explicit BitsetVisited(std::size_t capacity = 0)
      : capacity_(capacity), words_(word_count(capacity), 0) {}

  void reset() noexcept { std::ranges::fill(words_, std::uint64_t{0}); }

  bool insert(std::uint32_t id) noexcept {
    assert(id < capacity_);
    std::uint64_t& word = words_[id / 64];
    const std::uint64_t bit = std::uint64_t{1} << (id % 64);
    if ((word & bit) != 0) {
      return false;
    }
    word |= bit;
    return true;
  }

  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

  [[nodiscard]] bool contains(std::uint32_t id) const noexcept {
    assert(id < capacity_);
    return (words_[id / 64] & (std::uint64_t{1} << (id % 64))) != 0;
  }

 private:
  static std::size_t word_count(std::size_t capacity) { return (capacity + 63) / 64; }

  std::size_t capacity_;  // exact bound; the last word may have spare bits
  std::vector<std::uint64_t> words_;
};

class UnorderedSetVisited {
 public:
  explicit UnorderedSetVisited(std::size_t /*capacity*/ = 0) {}

  void reset() noexcept { seen_.clear(); }

  /// May throw std::bad_alloc (the graph's two-phase insert tolerates that).
  bool insert(std::uint32_t id) { return seen_.insert(id).second; }

  [[nodiscard]] bool contains(std::uint32_t id) const noexcept { return seen_.contains(id); }

 private:
  std::unordered_set<std::uint32_t> seen_;
};

}  // namespace vindex::graph
