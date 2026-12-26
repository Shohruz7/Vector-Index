// The bytes of a log segment (ADR 0015), and what a damaged one leads to.
#include "wal_format.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "index_files.hpp"
#include "persist/crc32c.hpp"
#include "persist/format.hpp"
#include "vindex/error.hpp"
#include "vindex/filter.hpp"
#include "vindex/index.hpp"

namespace {

using vindex::FormatError;
using vindex::persist::crc32c;
using vindex::persist::put;
using vindex::server::append_record;
using vindex::server::encode_payload;
using vindex::server::encode_segment_header;
using vindex::server::Record;
using vindex::server::Remove;
using vindex::server::Request;
using vindex::server::segment_header_bytes;
using vindex::server::SegmentReader;
using vindex::server::Upsert;

using Bytes = std::vector<std::byte>;
constexpr std::size_t dims = 2;
constexpr std::uint64_t first = 7;

std::vector<Request> requests() {
  return {Upsert{{.id = 1, .vector = {1.5F, -2.0F}, .tags = {}},
                 {.id = 2,
                  .vector = {0.0F, 3.0F},
                  .tags = {{.key = "lang", .value = "en"},
                           {.key = "", .value = std::uint64_t{2026}},
                           {.key = "lang", .value = ""}}}},
          Remove{1, 99}, Upsert{{.id = 1, .vector = {4.0F, 5.0F}, .tags = {}}}};
}

/// A segment with `all`, and where each record starts, plus the end.
struct Segment {
  Bytes bytes;
  std::vector<std::size_t> starts;
};
Segment segment(const std::vector<Request>& all) {
  const auto header = encode_segment_header(first);
  Segment s{.bytes = {header.begin(), header.end()}, .starts = {}};
  std::uint64_t lsn = first;
  for (const Request& r : all) {
    s.starts.push_back(s.bytes.size());
    append_record(s.bytes, lsn++, r, encode_payload(r));
  }
  s.starts.push_back(s.bytes.size());
  return s;
}

Record next(SegmentReader& reader) {
  auto record = reader.next();
  if (!record) {
    throw std::logic_error("no more records");
  }
  return *std::move(record);
}

struct ReadResult {
  std::size_t records = 0;
  std::size_t valid = 0;
  std::size_t torn = 0;
  std::string error;  // "" if nothing was thrown
};
ReadResult read(std::span<const std::byte> bytes, bool last = true) {
  ReadResult r;
  try {
    SegmentReader reader(bytes, "wal", first, dims, last);
    while (reader.next()) {
      ++r.records;
    }
    r.valid = reader.valid_bytes();
    r.torn = reader.torn_bytes();
  } catch (const FormatError& e) {
    r.error = e.what();
  }
  return r;
}

/// The error for one record of this type and payload, with correct checksums.
std::string payload_error(Bytes payload, std::uint8_t type = 1) {
  Bytes bytes = segment({}).bytes;
  append_record(bytes, first, Upsert{}, payload);
  const std::span record = std::span(bytes).subspan(segment_header_bytes);
  put(record, 4, type);
  put(record, 20, crc32c(record.first(20)));
  return read(bytes).error;
}

TEST(WalFormat, RoundTrip) {
  const std::vector<Request> all = requests();
  const Segment s = segment(all);
  SegmentReader reader(s.bytes, "wal", first, dims, false);
  for (std::size_t i = 0; i < all.size(); ++i) {
    const Record record = next(reader);
    EXPECT_EQ(record.lsn, first + i);
    ASSERT_EQ(record.request.index(), all[i].index());
    EXPECT_EQ(encode_payload(record.request), encode_payload(all[i]));
    EXPECT_EQ(reader.valid_bytes(), s.starts[i + 1]);
  }
  EXPECT_FALSE(reader.next());
  EXPECT_EQ(reader.torn_bytes(), 0U);
  EXPECT_EQ(reader.next_lsn(), first + all.size());

  SegmentReader again(s.bytes, "wal", first, dims, false);
  const Record record = next(again);
  const auto& points = std::get<Upsert>(record.request);
  ASSERT_EQ(points.size(), 2U);
  EXPECT_EQ(points[1].id, 2U);
  EXPECT_EQ(points[1].vector, (std::vector{0.0F, 3.0F}));
  ASSERT_EQ(points[1].tags.size(), 3U);
  EXPECT_EQ(points[1].tags[0].key, "lang");
  EXPECT_EQ(std::get<std::string>(points[1].tags[0].value), "en");
  EXPECT_EQ(std::get<std::uint64_t>(points[1].tags[1].value), 2026U);
}

// The seed was written by a separate Python program from the text of the ADR.
TEST(WalFormat, Version1HasNotChanged) {
  EXPECT_EQ(segment(requests()).bytes,
            vindex::test::read_bytes(std::filesystem::path(VINDEX_SOURCE_DIR) /
                                     "fuzz/wal_seeds/version1.log"));
}

TEST(WalFormat, EveryCutOfTheLastRecordKeepsTheOthers) {
  const Segment s = segment(requests());
  for (std::size_t size = s.starts[2]; size < s.bytes.size(); ++size) {
    const auto cut = std::span(s.bytes).first(size);
    const ReadResult r = read(cut);
    ASSERT_EQ(r.error, "") << size;
    ASSERT_EQ(r.records, 2U) << size;
    ASSERT_EQ(r.valid, s.starts[2]) << size;
    ASSERT_EQ(r.torn, size - s.starts[2]) << size;
    if (size > s.starts[2]) {  // in an earlier segment it can't be a torn write
      ASSERT_NE(read(cut, false).error.find("byte " + std::to_string(s.starts[2])),
                std::string::npos);
    }
  }
}

TEST(WalFormat, EveryFlippedBitIsDetected) {
  Segment s = segment(requests());
  for (std::size_t i = 0; i < s.bytes.size() * 8; ++i) {
    const std::size_t at = i / 8;
    s.bytes[at] ^= std::byte{1} << (i % 8);
    for (const bool last : {true, false}) {
      const ReadResult r = read(s.bytes, last);
      if (last && at >= s.starts[2]) {  // looks like a torn write
        ASSERT_EQ(r.error, "") << at;
        ASSERT_EQ(r.records, 2U) << at;
        ASSERT_EQ(r.valid, s.starts[2]) << at;
      } else {
        ASSERT_TRUE(r.error.starts_with("wal: byte ")) << at << ": " << r.error;
        if (at >= segment_header_bytes) {
          const std::size_t start = *(std::ranges::upper_bound(s.starts, at) - 1);
          ASSERT_NE(r.error.find("byte " + std::to_string(start) + ":"), std::string::npos)
              << r.error;
        }
      }
    }
    s.bytes[at] ^= std::byte{1} << (i % 8);
  }
}

TEST(WalFormat, ALogOfZerosAfterTheLastRecordIsATornWrite) {
  Segment s = segment(requests());
  s.bytes.resize(s.bytes.size() + 100);  // the file grew, but the data didn't reach the disk
  const ReadResult r = read(s.bytes);
  EXPECT_EQ(r.error, "");
  EXPECT_EQ(r.records, 3U);
  EXPECT_EQ(r.torn, 100U);
}

TEST(WalFormat, WrongLsnsAreRefused) {
  Bytes bytes = segment({Remove{1}}).bytes;
  append_record(bytes, first + 2, Remove{2}, encode_payload(Remove{2}));
  EXPECT_NE(read(bytes).error.find("has LSN 9, expected 8"), std::string::npos);
  EXPECT_THROW(SegmentReader(bytes, "wal", first + 1, dims, true), FormatError);
}

TEST(WalFormat, HeadersOfOtherFilesAndVersionsAreRefused) {
  Bytes bytes = segment({}).bytes;
  EXPECT_EQ(read(bytes).error, "");
  for (std::size_t size = 0; size < bytes.size(); ++size) {
    EXPECT_NE(read(std::span(bytes).first(size)).error, "") << size;
  }
  put(std::span(bytes), 4, std::uint32_t{2});
  EXPECT_NE(read(bytes).error.find("version 2"), std::string::npos);
  bytes[0] = std::byte{'X'};
  EXPECT_NE(read(bytes).error.find("not a log segment"), std::string::npos);
}

TEST(WalFormat, BadPayloadsWithCorrectChecksumsAreRefused) {
  const Bytes good = encode_payload(requests()[0]);
  ASSERT_EQ(payload_error(good), "");
  const auto changed = [&](const std::function<void(std::span<std::byte>)>& change) {
    Bytes p = good;
    change(p);
    return payload_error(p);
  };
  const auto expect = [](const std::string& error, const char* part) {
    EXPECT_NE(error.find(part), std::string::npos) << "'" << error << "' has no '" << part << "'";
  };
  constexpr auto huge = std::numeric_limits<std::uint32_t>::max();
  expect(payload_error(good, 3), "unknown type 3");
  expect(changed([&](auto p) { put(p, 0, huge); }), "too short");
  expect(changed([&](auto p) { put(p, 0, std::uint32_t{1}); }), "unexpected bytes");
  expect(changed([&](auto p) { put(p, 4, std::uint32_t{3}); }), "3 dims, expected 2");
  expect(changed([&](auto p) { put(p, 8, vindex::no_label); }), "reserved id");
  expect(changed([&](auto p) { put(p, 16, std::nanf("")); }), "not finite");
  expect(changed([&](auto p) { put(p, 24, huge); }), "too short");
  // The second point's first tag: key length at 48, "lang", kind at 60, value length at 61.
  expect(changed([&](auto p) { put(p, 48, std::numeric_limits<std::uint64_t>::max()); }),
         "too short");
  expect(changed([&](auto p) { put(p, 60, std::uint8_t{2}); }), "unknown kind of tag 2");
  for (std::size_t size = 0; size < good.size(); ++size) {
    EXPECT_NE(payload_error(Bytes(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(size))),
              "")
        << size;
  }
  Bytes ids = encode_payload(Remove{5});
  ASSERT_EQ(payload_error(ids, 2), "");
  put(std::span(ids), 0, std::uint32_t{2});
  expect(payload_error(ids, 2), "too short");
}

}  // namespace
