#include "bench_variant.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <string>

#include "vindex/error.hpp"

namespace vindex::bench {

namespace {

// A function-local static: built on first use, so a failed allocation reaches the caller.
const std::array<Variant, 6>& supported() {
  static const std::array<Variant, 6> list{{
      {.links = "flat", .visited = "generation", .prefetch = "off"},
      {.links = "nested", .visited = "generation", .prefetch = "off"},
      {.links = "flat", .visited = "unordered", .prefetch = "off"},
      {.links = "flat", .visited = "bitset", .prefetch = "off"},
      {.links = "flat", .visited = "generation", .prefetch = "next"},
      {.links = "flat", .visited = "generation", .prefetch = "all"},
  }};
  return list;
}

void set_once(std::string& field, bool& seen, std::string_view key, std::string_view value,
              std::initializer_list<std::string_view> allowed) {
  if (seen) {
    throw InvalidArgument(std::format("--variant: '{}' given twice", key));
  }
  if (std::ranges::find(allowed, value) == allowed.end()) {
    std::string list;
    for (const std::string_view a : allowed) {
      list += list.empty() ? "" : "|";
      list += a;
    }
    throw InvalidArgument(std::format("--variant: {} must be {}, got '{}'", key, list, value));
  }
  field = value;
  seen = true;
}

}  // namespace

std::string Variant::str() const {
  return std::format("links={},visited={},prefetch={}", links, visited, prefetch);
}

std::string Variant::suffix() const {
  if (links != "flat") {
    return "-" + links;
  }
  if (visited != "generation") {
    return "-" + visited;
  }
  if (prefetch != "off") {
    return "-prefetch-" + prefetch;
  }
  return "";
}

std::span<const Variant> supported_variants() { return supported(); }

Variant parse_variant(std::string_view text) {
  Variant v;
  bool links = false;
  bool visited = false;
  bool prefetch = false;
  std::size_t start = 0;
  while (true) {
    const std::size_t comma = text.find(',', start);
    const std::string_view item = text.substr(
        start, comma == std::string_view::npos ? std::string_view::npos : comma - start);
    const std::size_t eq = item.find('=');
    if (item.empty() || eq == std::string_view::npos) {
      throw InvalidArgument(std::format(
          "--variant: expected key=value items (links, visited, prefetch), got '{}'", text));
    }
    const std::string_view key = item.substr(0, eq);
    const std::string_view value = item.substr(eq + 1);
    if (key == "links") {
      set_once(v.links, links, key, value, {"flat", "nested"});
    } else if (key == "visited") {
      set_once(v.visited, visited, key, value, {"generation", "unordered", "bitset"});
    } else if (key == "prefetch") {
      set_once(v.prefetch, prefetch, key, value, {"off", "next", "all"});
    } else {
      throw InvalidArgument(
          std::format("--variant: unknown key '{}' (expected links, visited or prefetch)", key));
    }
    if (comma == std::string_view::npos) {
      break;
    }
    start = comma + 1;
  }
  if (std::ranges::find(supported(), v) == supported().end()) {
    std::string list;
    for (const Variant& s : supported()) {
      list += "\n  " + s.str();
    }
    throw InvalidArgument(
        std::format("--variant: {} is not built (each ablation changes one thing); supported:{}",
                    v.str(), list));
  }
  return v;
}

}  // namespace vindex::bench
