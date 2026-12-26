// The index file's header and section layout (ADR 0007).
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <span>
#include <string>
#include <vector>

#include "persist/crc32c.hpp"
#include "persist/format.hpp"
#include "vindex/error.hpp"
#include "vindex/metric.hpp"

namespace {

using vindex::FormatError;
using vindex::Metric;
using vindex::persist::crc32c;
using vindex::persist::decode_header;
using vindex::persist::encode_header;
using vindex::persist::get;
using vindex::persist::Header;
using vindex::persist::header_bytes;
using vindex::persist::layout;
using vindex::persist::put;
using vindex::persist::Section;
using vindex::persist::SectionId;

/// 5 vectors of 20 dims, M = 3, levels summing to 2, 16 bytes of tags.
Header example(bool int8, std::uint32_t version = 2) {
  Header h{.version = version,
           .dims = 20,
           .m = 3,
           .ef_construction = 40,
           .capacity = 9,
           .seed = 77,
           .count = 5,
           .parent_fallbacks = 1,
           .entry_point = 4,
           .metric = Metric::inner_product,
           .int8 = int8,
           .scale = int8 ? 0.5F : 0.0F,
           .offset = int8 ? -2.25 : 0.0,
           .sections = {}};
  const auto l = layout(h, 2, 16).value_or(vindex::persist::Layout{});
  h.sections = l.sections;
  h.file_size = l.file_size;
  for (Section& s : h.sections) {
    s.crc = static_cast<std::uint32_t>(s.id) * 1000;
  }
  return h;
}

/// A file with this header and zeros for sections.
std::vector<std::byte> file_with(const Header& h) {
  std::vector<std::byte> file(h.file_size);
  std::ranges::copy(encode_header(h), file.begin());
  return file;
}

std::string error_of(std::span<const std::byte> file) {
  try {
    (void)decode_header(file, "x.vidx");
  } catch (const FormatError& e) {
    return e.what();
  }
  return "no error";
}

TEST(IndexFormat, SectionsAreAlignedAndInOrder) {
  const Header h = example(true);
  // Rows: 20 floats = 80 -> 128 bytes; 20 codes -> 64 bytes. Blocks: (1 + 6) and (1 + 3) words.
  const std::vector<Section> want{
      {.id = SectionId::vectors, .crc = 1000, .offset = 4096, .length = 640},
      {.id = SectionId::codes, .crc = 2000, .offset = 4736, .length = 320},
      {.id = SectionId::layer0, .crc = 3000, .offset = 5056, .length = 140},
      {.id = SectionId::upper, .crc = 4000, .offset = 5248, .length = 32},
      {.id = SectionId::levels, .crc = 5000, .offset = 5312, .length = 5},
      {.id = SectionId::parents, .crc = 6000, .offset = 5376, .length = 20},
      {.id = SectionId::labels, .crc = 7000, .offset = 5440, .length = 40},
      {.id = SectionId::tombstones, .crc = 8000, .offset = 5504, .length = 8},
      {.id = SectionId::tags, .crc = 9000, .offset = 5568, .length = 16}};
  EXPECT_EQ(h.sections, want);
  EXPECT_EQ(h.file_size, 5584U);
  EXPECT_EQ(example(false).sections.size(), 8U);  // no codes
  EXPECT_EQ(example(true, 1).sections, std::vector<Section>(want.begin(), want.end() - 2));
  EXPECT_EQ(example(true, 1).file_size, 5480U);
}

TEST(IndexFormat, EveryFieldIsWhereTheAdrSaysItIs) {
  const Header h = example(true);
  const auto bytes = encode_header(h);
  EXPECT_EQ(get<char>(bytes, 0), 'V');
  EXPECT_EQ(get<char>(bytes, 1), 'I');
  EXPECT_EQ(get<char>(bytes, 2), 'D');
  EXPECT_EQ(get<char>(bytes, 3), 'X');
  EXPECT_EQ(get<std::uint32_t>(bytes, 4), 2U);
  EXPECT_EQ(get<std::uint64_t>(bytes, 8), 5584U);
  EXPECT_EQ(get<std::uint64_t>(bytes, 16), 20U);
  EXPECT_EQ(get<std::uint64_t>(bytes, 24), 3U);
  EXPECT_EQ(get<std::uint64_t>(bytes, 32), 40U);
  EXPECT_EQ(get<std::uint64_t>(bytes, 40), 9U);
  EXPECT_EQ(get<std::uint64_t>(bytes, 48), 77U);
  EXPECT_EQ(get<std::uint64_t>(bytes, 56), 5U);
  EXPECT_EQ(get<std::uint64_t>(bytes, 64), 1U);
  EXPECT_EQ(get<std::uint32_t>(bytes, 72), 4U);
  EXPECT_EQ(get<std::uint8_t>(bytes, 76), 1U);
  EXPECT_EQ(get<std::uint8_t>(bytes, 77), 1U);
  EXPECT_EQ(get<float>(bytes, 80), 0.5F);
  EXPECT_EQ(get<std::uint32_t>(bytes, 84), 9U);
  EXPECT_EQ(get<double>(bytes, 88), -2.25);
  EXPECT_EQ(get<std::uint32_t>(bytes, 96 + 24), 2U);  // second table entry: the codes
  EXPECT_EQ(get<std::uint32_t>(bytes, 96 + 28), 2000U);
  EXPECT_EQ(get<std::uint64_t>(bytes, 96 + 32), 4736U);
  EXPECT_EQ(get<std::uint64_t>(bytes, 96 + 40), 320U);
  EXPECT_EQ(get<std::uint32_t>(bytes, 4092), crc32c(std::span(bytes).first(4092)));
}

TEST(IndexFormat, HeaderRoundTrip) {
  for (const std::uint32_t version : {1U, 2U}) {
    for (const bool int8 : {false, true}) {
      const Header h = example(int8, version);
      EXPECT_EQ(decode_header(file_with(h), "x.vidx"), h);
    }
  }
}

TEST(IndexFormat, TheVersionDecidesWhichSectionsThereAre) {
  for (const std::uint32_t version : {1U, 2U}) {
    auto file = file_with(example(false, version));
    put(std::span(file), 4, 3 - version);
    put(std::span(file), 4092, crc32c(std::span<const std::byte>(file).first(4092)));
    EXPECT_NE(error_of(file).find("sections, expected"), std::string::npos) << error_of(file);
  }
}

TEST(IndexFormat, OverflowingSizesAreRejected) {
  Header h = example(false);
  h.dims = std::numeric_limits<std::uint64_t>::max() / 8;
  EXPECT_FALSE(layout(h, 0, 0));
  h = example(false);
  EXPECT_FALSE(layout(h, std::numeric_limits<std::uint64_t>::max() / 4, 0));
  EXPECT_FALSE(layout(h, 0, std::numeric_limits<std::uint64_t>::max()));
}

TEST(IndexFormat, OldAndNewVersionsAreNamedBeforeTheChecksum) {
  auto file = file_with(example(false));
  put(std::span(file), 4, std::uint32_t{3});  // the checksum is now wrong too
  EXPECT_NE(error_of(file).find("version 3"), std::string::npos) << error_of(file);
  EXPECT_NE(error_of(file).find("newer"), std::string::npos) << error_of(file);
  put(std::span(file), 4, std::uint32_t{0});
  EXPECT_NE(error_of(file).find("version 0"), std::string::npos) << error_of(file);
}

/// One changed header, with a correct checksum, and part of the message it must cause.
struct BadHeader {
  std::string name;
  bool int8 = false;
  std::function<void(std::span<std::byte>)> change;
  std::string message;
};

class IndexFormatErrors : public testing::TestWithParam<BadHeader> {};

TEST_P(IndexFormatErrors, AreRejected) {
  auto file = file_with(example(GetParam().int8));
  GetParam().change(file);
  put(std::span(file), 4092, crc32c(std::span<const std::byte>(file).first(4092)));
  const std::string error = error_of(file);
  EXPECT_TRUE(error.starts_with("x.vidx: header: ")) << error;
  EXPECT_NE(error.find(GetParam().message), std::string::npos) << error;
}

template <class T>
std::function<void(std::span<std::byte>)> set(std::size_t at, T value) {
  return [=](std::span<std::byte> file) { put(file, at, value); };
}

INSTANTIATE_TEST_SUITE_P(
    All, IndexFormatErrors,
    testing::Values(
        BadHeader{"Magic", false, set(0, 'v'), "magic"},
        BadHeader{"FileSize", false, set(8, std::uint64_t{5}), "file size"},
        BadHeader{"DimsZero", false, set(16, std::uint64_t{0}), "dims"},
        BadHeader{"DimsHuge", false, set(16, ~std::uint64_t{0}), "overflow"},
        BadHeader{"DimsOther", false, set(16, std::uint64_t{99}), "'vectors'"},
        BadHeader{"MTooSmall", false, set(24, std::uint64_t{1}), "m must be"},
        BadHeader{"MHuge", false, set(24, ~std::uint64_t{0}), "m is too large"},
        BadHeader{"EfZero", false, set(32, std::uint64_t{0}), "ef_construction"},
        BadHeader{"CapacityZero", false, set(40, std::uint64_t{0}), "capacity"},
        BadHeader{"CapacityHuge", false, set(40, ~std::uint64_t{0}), "capacity"},
        BadHeader{"CountAboveCapacity", false, set(56, std::uint64_t{10}), "exceeds capacity"},
        BadHeader{"EntryPoint", false, set(72, std::uint32_t{5}), "entry point"},
        BadHeader{"Metric", false, set(76, std::uint8_t{3}), "metric"},
        BadHeader{"Encoding", false, set(77, std::uint8_t{2}), "encoding"},
        BadHeader{"EncodingWithoutCodes", false, set(77, std::uint8_t{1}), "scale"},
        BadHeader{"ScaleOnF32", false, set(80, 1.0F), "unused"},
        BadHeader{"ScaleZero", true, set(80, 0.0F), "scale"},
        BadHeader{"ScaleNan", true, set(80, std::numeric_limits<float>::quiet_NaN()), "scale"},
        BadHeader{"OffsetInfinite", true, set(88, std::numeric_limits<double>::infinity()),
                  "offset"},
        BadHeader{"SectionCount", false, set(84, std::uint32_t{5}), "sections"},
        BadHeader{"SectionCountHuge", false, set(84, ~std::uint32_t{0}), "fit"},
        BadHeader{"UnknownSection", false, set(96, std::uint32_t{10}), "unknown section id 10"},
        BadHeader{"SectionOffset", false, set(96 + 8, std::uint64_t{4160}), "'vectors'"},
        BadHeader{"UpperNotWholeBlocks", false, set(96 + (2 * 24) + 16, std::uint64_t{33}),
                  "'upper layers'"},
        BadHeader{"UnusedByte", false, set(78, std::uint8_t{1}), "unused"},
        BadHeader{"UnusedTail", false, set(4000, std::uint8_t{1}), "unused"}),
    [](const auto& param) { return param.param.name; });

TEST(IndexFormat, WrongFileLengthsAreRejected) {
  auto file = file_with(example(false));
  EXPECT_NE(error_of({}).find("truncated"), std::string::npos);
  EXPECT_NE(error_of(std::span(file).first(header_bytes - 1)).find("truncated"), std::string::npos);
  EXPECT_NE(error_of(std::span(file).first(file.size() - 1)).find("truncated"), std::string::npos);
  file.push_back(std::byte{0});
  EXPECT_NE(error_of(file).find("expected"), std::string::npos);
}

}  // namespace
