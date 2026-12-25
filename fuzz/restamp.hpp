#pragma once

// Recomputes an index file's checksums after its bytes were changed, so that tests and the fuzzer
// reach the checks behind them (ADR 0007).

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

#include "persist/crc32c.hpp"
#include "persist/format.hpp"

namespace vindex::test {

/// Works on any bytes: entries of a damaged section table that point outside `file` are skipped.
inline void restamp(std::span<std::byte> file) {
  using persist::get;
  using persist::put;
  constexpr std::size_t at_crc = persist::header_bytes - 4;
  constexpr std::uint32_t max_sections = (at_crc - 96) / 24;
  if (file.size() < persist::header_bytes) {
    return;
  }
  const std::uint32_t sections = std::min(get<std::uint32_t>(file, 84), max_sections);
  for (std::size_t i = 0; i < sections; ++i) {
    const std::size_t entry = 96 + (i * 24);
    const auto offset = get<std::uint64_t>(file, entry + 8);
    const auto length = get<std::uint64_t>(file, entry + 16);
    if (offset <= file.size() && length <= file.size() - offset) {
      put(file, entry + 4, persist::crc32c(file.subspan(offset, length)));
    }
  }
  put(file, at_crc, persist::crc32c(file.first(at_crc)));
}

}  // namespace vindex::test
