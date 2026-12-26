#include "persist/format.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <string>

#include "distance/kernels.hpp"
#include "index_core.hpp"
#include "persist/crc32c.hpp"
#include "vindex/error.hpp"
#include "vindex/index.hpp"

namespace vindex::persist {

namespace {

// Byte offsets in the header (ADR 0007).
constexpr std::size_t at_magic = 0;
constexpr std::size_t at_version = 4;
constexpr std::size_t at_file_size = 8;
constexpr std::size_t at_dims = 16;
constexpr std::size_t at_m = 24;
constexpr std::size_t at_ef_construction = 32;
constexpr std::size_t at_capacity = 40;
constexpr std::size_t at_seed = 48;
constexpr std::size_t at_count = 56;
constexpr std::size_t at_parent_fallbacks = 64;
constexpr std::size_t at_entry_point = 72;
constexpr std::size_t at_metric = 76;
constexpr std::size_t at_encoding = 77;
constexpr std::size_t at_scale = 80;
constexpr std::size_t at_section_count = 84;
constexpr std::size_t at_offset = 88;
constexpr std::size_t at_table = 96;
constexpr std::size_t table_entry_bytes = 24;
constexpr std::size_t at_crc = header_bytes - 4;
constexpr std::size_t max_sections = (at_crc - at_table) / table_entry_bytes;

constexpr std::uint32_t magic = 0x58444956U;  // "VIDX", read as a little-endian u32

// Arithmetic on sizes that may come from a damaged file: once a step overflows, so does the result.
class Size {
 public:
  // NOLINTNEXTLINE(google-explicit-constructor,hicpp-explicit-conversions): reads as arithmetic
  Size(std::uint64_t v) : v_(v) {}
  friend Size operator+(Size a, Size b) {
    if (!a.v_ || !b.v_ || *a.v_ > max - *b.v_) {
      return overflow();
    }
    return *a.v_ + *b.v_;
  }
  friend Size operator*(Size a, Size b) {
    if (!a.v_ || !b.v_ || (*b.v_ != 0 && *a.v_ > max / *b.v_)) {
      return overflow();
    }
    return *a.v_ * *b.v_;
  }
  [[nodiscard]] Size aligned() const {
    const Size up = *this + (section_alignment - 1);
    return up.v_ ? Size(*up.v_ / section_alignment * section_alignment) : up;
  }
  [[nodiscard]] std::optional<std::uint64_t> value() const { return v_; }

 private:
  static constexpr std::uint64_t max = std::numeric_limits<std::uint64_t>::max();
  static Size overflow() {
    Size s(0);
    s.v_.reset();
    return s;
  }
  std::optional<std::uint64_t> v_;
};

[[noreturn]] void bad_header(std::string_view name, std::string_view problem) {
  throw FormatError(std::format("{}: header: {}", name, problem));
}

void check_values(const Header& h, std::string_view name) {
  try {
    (void)vindex::detail::validated({.dims = h.dims,
                                     .metric = h.metric,
                                     .m = h.m,
                                     .ef_construction = h.ef_construction,
                                     .capacity = h.capacity,
                                     .seed = h.seed});
  } catch (const InvalidArgument& e) {
    bad_header(name, e.what());
  }
  // An f32 index allocates its rows for the full capacity, which the file's size says nothing
  // about.
  if (!(Size(h.capacity) * (Size(h.dims) * sizeof(float)).aligned()).value()) {
    bad_header(name, std::format("capacity {} x {} dims overflows", h.capacity, h.dims));
  }
  if (h.count > h.capacity) {
    bad_header(name, std::format("count {} exceeds capacity {}", h.count, h.capacity));
  }
  if (h.count == 0 ? h.entry_point != no_id : h.entry_point >= h.count) {
    bad_header(name, std::format("entry point {} with {} ids", h.entry_point, h.count));
  }
  if (!h.int8) {
    return;
  }
  if (h.count == 0) {
    bad_header(name, "an int8 index can't be empty");
  }
  if (h.dims > distance::max_i8_dims) {
    bad_header(name, std::format("{} dims, at most {} for int8", h.dims, distance::max_i8_dims));
  }
  if (!std::isfinite(h.scale) || h.scale <= 0.0F || !std::isfinite(h.offset)) {
    bad_header(name, std::format("int8 scale {} or offset {} is invalid", h.scale, h.offset));
  }
}

void check_sections(const Header& h, std::string_view name) {
  for (const Section& s : h.sections) {
    if (to_string(s.id) == "unknown") {
      bad_header(name, std::format("unknown section id {}", static_cast<std::uint32_t>(s.id)));
    }
  }
  const auto upper = std::ranges::find(h.sections, SectionId::upper, &Section::id);
  if (upper == h.sections.end()) {
    bad_header(name, "no section 'upper layers'");
  }
  // m passed check_values, so the block size is small and not 0.
  const std::uint64_t block = (1 + h.m) * sizeof(std::uint32_t);
  // Only the tags themselves say how long they are: IndexFile checks that.
  const auto tags = std::ranges::find(h.sections, SectionId::tags, &Section::id);
  const std::optional<Layout> expected =
      layout(h, upper->length / block, tags == h.sections.end() ? 0 : tags->length);
  if (!expected) {
    bad_header(name, "the section sizes overflow");
  }
  if (h.sections.size() != expected->sections.size()) {
    bad_header(name, std::format("{} sections, expected {}", h.sections.size(),
                                 expected->sections.size()));
  }
  for (std::size_t i = 0; i < h.sections.size(); ++i) {
    Section want = expected->sections[i];
    want.crc = h.sections[i].crc;
    if (h.sections[i] != want) {
      bad_header(name, std::format("section '{}' is not where, or not as long as, it should be",
                                   to_string(want.id)));
    }
  }
  if (h.file_size != expected->file_size) {
    bad_header(name, std::format("file size field is {}, but the sections end at {}", h.file_size,
                                 expected->file_size));
  }
}

}  // namespace

std::string_view to_string(SectionId id) noexcept {
  switch (id) {
    case SectionId::vectors:
      return "vectors";
    case SectionId::codes:
      return "int8 codes";
    case SectionId::layer0:
      return "layer 0";
    case SectionId::upper:
      return "upper layers";
    case SectionId::levels:
      return "levels";
    case SectionId::parents:
      return "parents";
    case SectionId::labels:
      return "labels";
    case SectionId::tombstones:
      return "tombstones";
    case SectionId::tags:
      return "tags";
  }
  return "unknown";
}

const Section& Header::section(SectionId id) const {
  const auto found = std::ranges::find(sections, id, &Section::id);
  assert(found != sections.end());
  return *found;
}

std::optional<Layout> layout(const Header& h, std::uint64_t level_sum, std::uint64_t tag_bytes) {
  constexpr std::uint64_t word = sizeof(std::uint32_t);
  const Size count = h.count;
  const Size m = h.m;
  Layout out;
  Size end = header_bytes;
  bool fits = true;
  const auto add = [&](SectionId id, Size length) {
    const Size offset = end.aligned();
    end = offset + length;
    fits = fits && end.value().has_value();
    out.sections.push_back({.id = id,
                            .crc = 0,
                            .offset = offset.value().value_or(0),
                            .length = length.value().value_or(0)});
  };
  add(SectionId::vectors, count * (Size(h.dims) * sizeof(float)).aligned());
  if (h.int8) {
    add(SectionId::codes, count * Size(h.dims).aligned());
  }
  add(SectionId::layer0, count * (Size(1) + Size(2) * m) * word);
  add(SectionId::upper, Size(level_sum) * (Size(1) + m) * word);
  add(SectionId::levels, count);
  add(SectionId::parents, count * word);
  add(SectionId::labels, count * sizeof(std::uint64_t));
  if (h.version >= 2) {
    // Not (count + 63) / 64, which could overflow.
    add(SectionId::tombstones,
        Size((h.count / 64) + (h.count % 64 != 0 ? 1U : 0U)) * sizeof(std::uint64_t));
    add(SectionId::tags, tag_bytes);
  }
  if (!fits) {
    return std::nullopt;
  }
  out.file_size = end.value().value_or(0);
  return out;
}

std::array<std::byte, header_bytes> encode_header(const Header& h) {
  assert(h.sections.size() <= max_sections);
  std::array<std::byte, header_bytes> out{};
  put(out, at_magic, magic);
  put(out, at_version, h.version);
  put(out, at_file_size, h.file_size);
  put(out, at_dims, h.dims);
  put(out, at_m, h.m);
  put(out, at_ef_construction, h.ef_construction);
  put(out, at_capacity, h.capacity);
  put(out, at_seed, h.seed);
  put(out, at_count, h.count);
  put(out, at_parent_fallbacks, h.parent_fallbacks);
  put(out, at_entry_point, h.entry_point);
  put(out, at_metric, static_cast<std::uint8_t>(h.metric));
  put(out, at_encoding, static_cast<std::uint8_t>(h.int8 ? 1 : 0));
  put(out, at_scale, h.scale);
  put(out, at_section_count, static_cast<std::uint32_t>(h.sections.size()));
  put(out, at_offset, h.offset);
  for (std::size_t i = 0; i < h.sections.size(); ++i) {
    const std::size_t at = at_table + (i * table_entry_bytes);
    put(out, at, static_cast<std::uint32_t>(h.sections[i].id));
    put(out, at + 4, h.sections[i].crc);
    put(out, at + 8, h.sections[i].offset);
    put(out, at + 16, h.sections[i].length);
  }
  put(out, at_crc, crc32c(std::span<const std::byte>(out).first(at_crc)));
  return out;
}

Header decode_header(std::span<const std::byte> file, std::string_view name) {
  if (file.size() < header_bytes) {
    bad_header(name, std::format("truncated: the file has {} bytes, the header alone needs {}",
                                 file.size(), header_bytes));
  }
  const std::span<const std::byte> bytes = file.first(header_bytes);
  if (get<std::uint32_t>(bytes, at_magic) != magic) {
    bad_header(name, "not a vindex index file (wrong magic)");
  }
  // Before the checksum: a newer version may have put that somewhere else.
  const auto version = get<std::uint32_t>(bytes, at_version);
  if (version == 0 || version > format_version) {
    bad_header(name,
               std::format("format version {}, but this library reads only versions 1 to {}{}",
                           version, format_version, version == 0 ? "" : "; the file is newer"));
  }
  if (get<std::uint32_t>(bytes, at_crc) != crc32c(bytes.first(at_crc))) {
    bad_header(name, "checksum mismatch: the file is damaged");
  }

  Header h{.version = version,
           .file_size = get<std::uint64_t>(bytes, at_file_size),
           .dims = get<std::uint64_t>(bytes, at_dims),
           .m = get<std::uint64_t>(bytes, at_m),
           .ef_construction = get<std::uint64_t>(bytes, at_ef_construction),
           .capacity = get<std::uint64_t>(bytes, at_capacity),
           .seed = get<std::uint64_t>(bytes, at_seed),
           .count = get<std::uint64_t>(bytes, at_count),
           .parent_fallbacks = get<std::uint64_t>(bytes, at_parent_fallbacks),
           .entry_point = get<std::uint32_t>(bytes, at_entry_point),
           .metric = static_cast<Metric>(get<std::uint8_t>(bytes, at_metric)),
           .int8 = get<std::uint8_t>(bytes, at_encoding) == 1,
           .scale = get<float>(bytes, at_scale),
           .offset = get<double>(bytes, at_offset),
           .sections = {}};
  const auto section_count = get<std::uint32_t>(bytes, at_section_count);
  if (section_count > max_sections) {
    bad_header(name, std::format("{} sections don't fit in the header", section_count));
  }
  for (std::size_t i = 0; i < section_count; ++i) {
    const std::size_t at = at_table + (i * table_entry_bytes);
    h.sections.push_back({.id = static_cast<SectionId>(get<std::uint32_t>(bytes, at)),
                          .crc = get<std::uint32_t>(bytes, at + 4),
                          .offset = get<std::uint64_t>(bytes, at + 8),
                          .length = get<std::uint64_t>(bytes, at + 16)});
  }
  check_values(h, name);
  check_sections(h, name);
  if (h.file_size != file.size()) {
    bad_header(name, std::format("the file has {} bytes, expected {}{}", file.size(), h.file_size,
                                 file.size() < h.file_size ? " (truncated)" : ""));
  }
  // Everything the fields above don't cover must be zero: unused bytes, an unknown encoding, a
  // scale on an f32 index.
  Header canonical = h;
  if (!h.int8) {
    canonical.scale = 0.0F;
    canonical.offset = 0.0;
  }
  if (!std::ranges::equal(encode_header(canonical), bytes)) {
    bad_header(name, "unknown encoding, or data in an unused field");
  }
  return h;
}

}  // namespace vindex::persist
