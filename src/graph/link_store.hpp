#pragma once

// Neighbour lists (ADR 0001). Both stores satisfy the LinkStore concept and are exact
// equivalents; they differ only in memory layout.
//
// FlatLinkStore (default). Layer 0: one flat array of fixed blocks [count: u32][M0 x u32], indexed
// by id and pre-allocated for the full capacity, so finding a node's list is arithmetic with no
// pointer chase. Upper layers (about 1/M of the nodes): one fixed block of the same shape per node
// with level >= 1, reached through a per-node pointer.

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

namespace vindex::graph {

// Block offsets are id * (1 + M0) with id < 2^32 and M0 < 2^31: needs a 64-bit size_t.
static_assert(sizeof(std::size_t) == 8, "vindex requires a 64-bit size_t");

/// A neighbour list being read while a writer may be rewriting it: every element is loaded with
/// acquire, so whatever its inserter wrote before publishing that id is visible to the reader.
inline auto loaded(std::span<const std::atomic<std::uint32_t>> ids) {
  return ids | std::views::transform([](const std::atomic<std::uint32_t>& id) noexcept {
           return id.load(std::memory_order_acquire);
         });
}

/// Safe for concurrent readers (ADR 0003): nothing a reader can reach is moved or freed. A read
/// that overlaps replace_neighbors() may mix the old and new list, but every id it returns was put
/// in this list at some point. Writers to the same node must exclude each other.
class FlatLinkStore {
 public:
  FlatLinkStore(std::size_t capacity, std::size_t m, std::size_t m0)
      : m_(m), m0_(m0), layer0_(capacity * (1 + m0)), upper_(capacity) {}

  /// Registers node id with empty lists on levels 0..level and none above. May allocate (and
  /// throw); calling it again for the same id (after a failed insert) resets that node's lists.
  /// Precondition: no list links to id yet.
  void add_node(std::uint32_t id, std::size_t level) {
    assert(id < upper_.size());
    auto block = level == 0 ? nullptr : std::make_unique<std::vector<Word>>(level * (1 + m_));
    if (block || upper_[id]) {
      upper_bytes_->fetch_add(bytes_of(block.get()) - bytes_of(upper_[id].get()),
                              std::memory_order_relaxed);  // wraps around if it shrinks: fine
    }
    upper_[id] = std::move(block);
    words_of(id, 0)[0].store(0, std::memory_order_relaxed);
  }

  [[nodiscard]] std::size_t max_degree(std::size_t level) const noexcept {
    return level == 0 ? m0_ : m_;
  }

  [[nodiscard]] auto neighbors(std::uint32_t id, std::size_t level) const {
    const std::span<const Word> words = words_of(id, level);
    return loaded(words.subspan(1, words[0].load(std::memory_order_acquire)));
  }

  /// Every list already has room for max_degree ids.
  static void reserve_neighbors(std::uint32_t /*id*/, std::size_t /*level*/,
                                std::size_t /*n*/) noexcept {}

  /// Replaces id's list on `level` (node already added at that level). Does not allocate and
  /// cannot throw: this is the commit step of an insert. Precondition: list.size() <= max_degree.
  void replace_neighbors(std::uint32_t id, std::size_t level,
                         const std::vector<std::uint32_t>& list) noexcept {
    assert(list.size() <= max_degree(level));
    const std::span<Word> words = words_of(id, level);
    for (std::size_t i = 0; i < list.size(); ++i) {
      words[i + 1].store(list[i], std::memory_order_release);
    }
    // Last, so a reader never sees a count that covers a word no list has filled yet.
    words[0].store(static_cast<std::uint32_t>(list.size()), std::memory_order_release);
  }

  /// Copying convenience for tests and setup.
  void set_neighbors(std::uint32_t id, std::size_t level, std::span<const std::uint32_t> ids) {
    replace_neighbors(id, level, std::vector<std::uint32_t>(ids.begin(), ids.end()));
  }

  /// Heap bytes held: the layer-0 block array and the pointer table (paid for the full capacity up
  /// front), and every upper-layer block. Allocator overhead not included. O(1), and safe during
  /// inserts.
  [[nodiscard]] std::size_t memory_bytes() const noexcept {
    return (layer0_.capacity() * sizeof(Word)) + (upper_.capacity() * sizeof(upper_[0])) +
           upper_bytes_->load(std::memory_order_relaxed);
  }

 private:
  using Word = std::atomic<std::uint32_t>;

  static std::size_t bytes_of(const std::vector<Word>* block) noexcept {
    return block == nullptr ? 0 : sizeof(std::vector<Word>) + (block->capacity() * sizeof(Word));
  }

  // [count][max_degree x id]
  [[nodiscard]] std::span<const Word> words_of(std::uint32_t id, std::size_t level) const {
    if (level == 0) {
      return std::span(layer0_).subspan(id * (1 + m0_), 1 + m0_);
    }
    assert(upper_[id] && level * (1 + m_) <= upper_[id]->size());
    return std::span<const Word>(*upper_[id]).subspan((level - 1) * (1 + m_), 1 + m_);
  }
  [[nodiscard]] std::span<Word> words_of(std::uint32_t id, std::size_t level) {
    if (level == 0) {
      return std::span(layer0_).subspan(id * (1 + m0_), 1 + m0_);
    }
    assert(upper_[id] && level * (1 + m_) <= upper_[id]->size());
    return std::span(*upper_[id]).subspan((level - 1) * (1 + m_), 1 + m_);
  }

  std::size_t m_;
  std::size_t m0_;
  std::vector<Word> layer0_;                               // capacity x (1 + M0)
  std::vector<std::unique_ptr<std::vector<Word>>> upper_;  // id -> level x (1 + M), or null
  // Of all blocks in upper_. On the heap, so that the store stays movable.
  std::unique_ptr<std::atomic<std::size_t>> upper_bytes_ =
      std::make_unique<std::atomic<std::size_t>>();
};

/// The straightforward layout, kept as the M4 "before" row: one growable vector per node per
/// level, layer 0 included. Each list is its own heap allocation. Single-threaded only.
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

  /// Makes room for a list of min(n, max_degree) ids.
  void reserve_neighbors(std::uint32_t id, std::size_t level, std::size_t n) {
    lists_[id][level].reserve(std::min(n, max_degree(level)));
  }

  /// Precondition: reserve_neighbors() made room, so this does not allocate.
  // NOLINTNEXTLINE(bugprone-exception-escape): assign() only allocates beyond the capacity
  void replace_neighbors(std::uint32_t id, std::size_t level,
                         const std::vector<std::uint32_t>& list) noexcept {
    assert(list.size() <= max_degree(level) && level < lists_[id].size() &&
           list.size() <= lists_[id][level].capacity());
    lists_[id][level].assign(list.begin(), list.end());
  }

  void set_neighbors(std::uint32_t id, std::size_t level, std::span<const std::uint32_t> ids) {
    reserve_neighbors(id, level, ids.size());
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
