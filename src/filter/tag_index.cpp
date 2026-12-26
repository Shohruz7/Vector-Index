#include "filter/tag_index.hpp"

#include <algorithm>
#include <bit>
#include <cassert>
#include <map>
#include <string>
#include <utility>
#include <variant>

namespace vindex::filter {

namespace {

constexpr std::size_t words(std::size_t bits) { return (bits + 63) / 64; }

void set(std::span<std::uint64_t> bits, std::uint32_t id) noexcept {
  bits[id / 64] |= std::uint64_t{1} << (id % 64);
}

bool has(std::span<const std::uint64_t> bits, std::uint32_t id) noexcept {
  return (bits[id / 64] >> (id % 64) & 1U) != 0;
}

// The set of `value`, new if there is none. The string is copied first and then moved in: when
// std::variant's copy constructor runs out of memory, libstdc++ destroys a value that was never
// made (seen with GCC 13, UBSan).
IdSet& set_of(std::map<TagValue, IdSet>& values, const TagValue& value) {
  const auto found = values.find(value);
  if (found != values.end()) {
    return found->second;
  }
  if (const auto* text = std::get_if<std::string>(&value)) {
    std::string copy = *text;
    return values.try_emplace(TagValue(std::move(copy))).first->second;
  }
  return values.try_emplace(value).first->second;
}

}  // namespace

void IdSet::add(std::uint32_t id, std::size_t capacity) {
  assert(id < capacity);
  // One vector's tags are added in one go, so a repeated id is the last one of the list.
  if (is_bitmap() ? has(bits_, id) : !list_.empty() && list_.back() == id) {
    return;
  }
  if (!is_bitmap() && size_ < capacity / 32) {
    list_.push_back(id);
  } else {
    if (!is_bitmap()) {
      std::vector<std::uint64_t> bits(words(capacity));
      add_to(bits);
      bits_.swap(bits);
      std::vector<std::uint32_t>().swap(list_);
    }
    set(bits_, id);
  }
  ++size_;
}

void IdSet::erase(std::uint32_t id) noexcept {
  if (is_bitmap()) {
    if (has(bits_, id)) {
      bits_[id / 64] &= ~(std::uint64_t{1} << (id % 64));
      --size_;
    }
    return;
  }
  // From the back: only an id that was just added is ever taken out.
  const auto found = std::ranges::find(list_.rbegin(), list_.rend(), id);
  if (found != list_.rend()) {
    list_.erase(std::next(found).base());
    --size_;
  }
}

void IdSet::add_to(std::span<std::uint64_t> bitmap) const noexcept {
  for (std::size_t w = 0; w < bits_.size(); ++w) {
    bitmap[w] |= bits_[w];
  }
  for (const std::uint32_t id : list_) {
    set(bitmap, id);
  }
}

std::vector<std::uint32_t> IdSet::sorted() const {
  std::vector<std::uint32_t> out = list_;
  std::ranges::sort(out);
  out.reserve(size_);
  for (std::size_t w = 0; w < bits_.size(); ++w) {
    for (std::uint64_t left = bits_[w]; left != 0; left &= left - 1) {
      out.push_back(
          static_cast<std::uint32_t>((w * 64) + static_cast<std::size_t>(std::countr_zero(left))));
    }
  }
  return out;
}

void TagIndex::add(std::uint32_t id, std::span<const Tag> tags) {
  try {
    for (const Tag& tag : tags) {
      set_of(tags_[tag.key], tag.value).add(id, capacity_);
    }
  } catch (...) {
    undo(id, tags);
    throw;
  }
}

// NOLINTNEXTLINE(bugprone-exception-escape): libstdc++ could only throw for a wrong value type
void TagIndex::undo(std::uint32_t id, std::span<const Tag> tags) noexcept {
  for (const Tag& tag : tags) {
    const auto key = tags_.find(tag.key);
    if (key == tags_.end()) {
      continue;
    }
    const auto value = key->second.find(tag.value);
    if (value != key->second.end()) {
      value->second.erase(id);
      if (value->second.size() == 0) {
        key->second.erase(value);
      }
    }
    if (key->second.empty()) {
      tags_.erase(key);
    }
  }
}

void TagIndex::add(const std::string& key, const TagValue& value,
                   std::span<const std::uint32_t> ids) {
  if (ids.empty()) {
    return;
  }
  IdSet& set = set_of(tags_[key], value);
  for (const std::uint32_t id : ids) {
    set.add(id, capacity_);
  }
}

std::vector<std::uint64_t> TagIndex::matching(const Filter& filter, std::size_t n) const {
  assert(n <= capacity_);
  std::vector<std::uint64_t> out(words(capacity_));
  if (filter.empty()) {
    std::fill_n(out.begin(), n / 64, ~std::uint64_t{0});
    if (n % 64 != 0) {
      out[n / 64] = (std::uint64_t{1} << (n % 64)) - 1;
    }
    return out;
  }
  const auto add_matches = [&](const Condition& condition, std::span<std::uint64_t> bitmap) {
    const auto key = tags_.find(condition.key);
    if (key == tags_.end()) {
      return;
    }
    for (const TagValue& wanted : condition.any_of) {
      if (const auto value = key->second.find(wanted); value != key->second.end()) {
        value->second.add_to(bitmap);
      }
    }
  };
  add_matches(filter.front(), out);
  std::vector<std::uint64_t> next;
  for (const Condition& condition : std::span(filter).subspan(1)) {
    next.assign(out.size(), 0);
    add_matches(condition, next);
    for (std::size_t w = 0; w < out.size(); ++w) {
      out[w] &= next[w];
    }
  }
  return out;
}

std::size_t TagIndex::size() const noexcept {
  std::size_t n = 0;
  for (const auto& [key, values] : tags_) {
    n += values.size();
  }
  return n;
}

}  // namespace vindex::filter
