#pragma once

// Tags on vectors, and filters over them (ADR 0006): Index::add and Index::search_filtered.

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace vindex {

/// The number 1 and the string "1" are different values.
using TagValue = std::variant<std::uint64_t, std::string>;

/// A vector can have several tags with the same key. Repeating a tag changes nothing.
struct Tag {
  std::string key;
  TagValue value;
};

/// Holds for a vector that has a tag with this key and one of these values.
struct Condition {
  std::string key;
  std::vector<TagValue> any_of;  // empty: holds for no vector
};

/// Matches the vectors for which every condition holds. An empty filter matches all of them.
using Filter = std::vector<Condition>;

}  // namespace vindex
