#pragma once

// Which vectors have which tag (ADR 0006). Not thread-safe: IndexCore locks.

#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "vindex/filter.hpp"

namespace vindex::filter {

/// The ids that have one tag: a list, or a bitmap once that is no larger.
class IdSet {
 public:
  /// Adds an id below `capacity`. If it throws, the set is unchanged.
  void add(std::uint32_t id, std::size_t capacity);
  /// Does nothing if the id isn't there.
  void erase(std::uint32_t id) noexcept;
  void add_to(std::span<std::uint64_t> bitmap) const noexcept;
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] bool is_bitmap() const noexcept { return !bits_.empty(); }
  [[nodiscard]] std::vector<std::uint32_t> sorted() const;

 private:
  std::vector<std::uint32_t> list_;  // in the order they were added; empty once bits_ is used
  std::vector<std::uint64_t> bits_;
  std::size_t size_ = 0;
};

class TagIndex {
 public:
  /// Every id must be below `capacity`.
  explicit TagIndex(std::size_t capacity) : capacity_(capacity) {}

  /// Gives a new id its tags. If it throws, nothing has changed.
  void add(std::uint32_t id, std::span<const Tag> tags);
  /// Takes them back. Tags the id doesn't have are ignored.
  void undo(std::uint32_t id, std::span<const Tag> tags) noexcept;
  /// Gives one tag to several ids. If it throws, some of them may have it.
  void add(const std::string& key, const TagValue& value, std::span<const std::uint32_t> ids);

  /// A bitmap of `capacity` bits: the ids that match, out of the first `n`. No tagged id may be n
  /// or above.
  [[nodiscard]] std::vector<std::uint64_t> matching(const Filter& filter, std::size_t n) const;

  /// Number of different tags.
  [[nodiscard]] std::size_t size() const noexcept;

  /// visit(key, value, const IdSet&) for every tag, ordered by key and then value (numbers before
  /// strings). No set is empty.
  template <class Visit>
  void for_each(const Visit& visit) const {
    for (const auto& [key, values] : tags_) {
      for (const auto& [value, ids] : values) {
        visit(key, value, ids);
      }
    }
  }

 private:
  std::size_t capacity_;
  std::map<std::string, std::map<TagValue, IdSet>> tags_;
};

}  // namespace vindex::filter
