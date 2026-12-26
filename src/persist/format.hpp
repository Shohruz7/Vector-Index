#pragma once

// The bytes of an index file, versions 1 and 2 (ADR 0007): the header, and where every section
// goes. Pure functions on memory; index_file.hpp does the reading and writing.

#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <vector>

#include "vindex/metric.hpp"

namespace vindex::persist {

static_assert(std::endian::native == std::endian::little,
              "index files are little-endian and their rows are used in place");

/// The version that is written. Older ones can still be read.
inline constexpr std::uint32_t format_version = 2;
inline constexpr std::size_t header_bytes = 4096;
/// Every section starts at a multiple of this, and rows are padded to it.
inline constexpr std::size_t section_alignment = 64;
/// Entry point of an empty index, and parent of the root and of gaps.
inline constexpr std::uint32_t no_id = 0xFFFFFFFFU;

/// In file order. The values are part of the format.
// NOLINTNEXTLINE(performance-enum-size): stored as a u32
enum class SectionId : std::uint32_t {
  vectors = 1,
  codes = 2,
  layer0 = 3,
  upper = 4,
  levels = 5,
  parents = 6,
  labels = 7,
  tombstones = 8,  // since version 2
  tags = 9,        // since version 2
};
[[nodiscard]] std::string_view to_string(SectionId id) noexcept;

struct Section {
  SectionId id = SectionId::vectors;
  std::uint32_t crc = 0;
  std::uint64_t offset = 0;
  std::uint64_t length = 0;
  bool operator==(const Section&) const = default;
};

struct Header {
  std::uint32_t version = format_version;
  std::uint64_t file_size = 0;
  std::uint64_t dims = 0;
  std::uint64_t m = 0;
  std::uint64_t ef_construction = 0;
  std::uint64_t capacity = 0;
  std::uint64_t seed = 0;
  std::uint64_t count = 0;  // ids in use, gaps included
  std::uint64_t parent_fallbacks = 0;
  std::uint32_t entry_point = no_id;
  Metric metric = Metric::l2;
  bool int8 = false;
  float scale = 0.0F;   // int8 only
  double offset = 0.0;  // int8 only
  std::vector<Section> sections;

  /// Precondition (asserted): the section exists.
  [[nodiscard]] const Section& section(SectionId id) const;
  bool operator==(const Header&) const = default;
};

/// The value at byte `at`. Precondition (asserted): it lies inside `bytes`.
template <class T>
  requires std::is_trivially_copyable_v<T>
[[nodiscard]] T get(std::span<const std::byte> bytes, std::size_t at) {
  assert(at <= bytes.size() && sizeof(T) <= bytes.size() - at);
  std::array<std::byte, sizeof(T)> raw{};
  for (std::size_t i = 0; i < sizeof(T); ++i) {
    raw[i] = bytes[at + i];
  }
  return std::bit_cast<T>(raw);
}

/// Writes `value` at byte `at`. Precondition (asserted): it fits inside `bytes`.
template <class T>
  requires std::is_trivially_copyable_v<T>
void put(std::span<std::byte> bytes, std::size_t at, T value) {
  assert(at <= bytes.size() && sizeof(T) <= bytes.size() - at);
  const auto raw = std::bit_cast<std::array<std::byte, sizeof(T)>>(value);
  for (std::size_t i = 0; i < sizeof(T); ++i) {
    bytes[at + i] = raw[i];
  }
}

struct Layout {
  std::vector<Section> sections;  // CRCs are 0
  std::uint64_t file_size = 0;
};
/// Where the sections of an index with h's version, dims, m, count and encoding go. `level_sum` is
/// the sum of all node levels, `tag_bytes` the length of the tags. nullopt if a size overflows 64
/// bits.
[[nodiscard]] std::optional<Layout> layout(const Header& h, std::uint64_t level_sum,
                                           std::uint64_t tag_bytes);

/// The header's bytes, checksum included.
[[nodiscard]] std::array<std::byte, header_bytes> encode_header(const Header& h);

/// Decodes and checks the header of `file` (the whole file): magic, version, checksum, value
/// limits, and a section table that matches the layout and the file's size. The levels aren't read,
/// so the caller must still compare their sum with the upper section's length. Throws FormatError
/// starting with `name`.
[[nodiscard]] Header decode_header(std::span<const std::byte> file, std::string_view name);

}  // namespace vindex::persist
