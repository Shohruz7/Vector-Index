#pragma once

// The HNSW variants vindex-bench can run (M4 ablations, ADR 0001): the default and five
// variants that each change one thing. Every variant returns the same ids as the default
// (tests/hnsw_variants_test.cpp), so they are compared at equal ef (ADR 0010 amendment).

#include <span>
#include <string>
#include <string_view>

namespace vindex::bench {

struct Variant {
  std::string links = "flat";          // flat | nested
  std::string visited = "generation";  // generation | unordered | bitset
  std::string prefetch = "off";        // off | next | all

  bool operator==(const Variant&) const = default;

  /// "links=flat,visited=generation,prefetch=off": the form --variant accepts.
  [[nodiscard]] std::string str() const;
  /// Run-name suffix: "" for the default, otherwise "-nested", "-unordered", "-bitset",
  /// "-prefetch-next" or "-prefetch-all".
  [[nodiscard]] std::string suffix() const;
};

/// The variants this build can run, the default first.
[[nodiscard]] std::span<const Variant> supported_variants();

/// Parses "key=value,..." (keys links, visited, prefetch; omitted keys keep the default). Throws
/// InvalidArgument on an empty item, a missing '=', an unknown or repeated key, an unknown value,
/// or a combination that is not in supported_variants() (the message lists the supported ones).
[[nodiscard]] Variant parse_variant(std::string_view text);

}  // namespace vindex::bench
