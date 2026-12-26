#pragma once

// The bytes of a log segment, version 1 (ADR 0015): a header, then one record per request. Pure
// functions on memory; wal.hpp does the reading and writing.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "vindex/filter.hpp"

namespace vindex::server {

struct Point {
  std::uint64_t id = 0;
  std::vector<float> vector;
  std::vector<Tag> tags;
};
using Upsert = std::vector<Point>;
using Remove = std::vector<std::uint64_t>;
using Request = std::variant<Upsert, Remove>;

inline constexpr std::uint32_t wal_version = 1;
inline constexpr std::size_t segment_header_bytes = 24;
inline constexpr std::size_t record_header_bytes = 24;

[[nodiscard]] std::array<std::byte, segment_header_bytes> encode_segment_header(
    std::uint64_t first_lsn);

/// The request as a record's payload. Precondition (asserted): all vectors have the same length.
[[nodiscard]] std::vector<std::byte> encode_payload(const Request& request);

/// Appends a whole record to `out`. Precondition (asserted): the payload is under 4 GiB.
void append_record(std::vector<std::byte>& out, std::uint64_t lsn, const Request& request,
                   std::span<const std::byte> payload);

struct Record {
  std::uint64_t lsn = 0;
  Request request;
};

/// Reads a segment record by record and applies ADR 0015's rule for damage. Throws FormatError,
/// starting with `name` and giving the offset, for everything but a torn write at the very end of
/// the log.
class SegmentReader {
 public:
  /// `file` must outlive the reader. `first_lsn` is the LSN the segment must start with, `dims`
  /// the length its vectors must have. Only the `last` segment of a log may end in a torn write.
  SegmentReader(std::span<const std::byte> file, std::string name, std::uint64_t first_lsn,
                std::size_t dims, bool last);

  /// nullopt at the end.
  [[nodiscard]] std::optional<Record> next();

  /// Bytes up to the end of the last record that next() returned.
  [[nodiscard]] std::size_t valid_bytes() const noexcept { return at_; }
  /// After next() returned nullopt: bytes of a torn write behind the last record.
  [[nodiscard]] std::size_t torn_bytes() const noexcept { return file_.size() - at_; }
  [[nodiscard]] std::uint64_t next_lsn() const noexcept { return next_lsn_; }

 private:
  [[noreturn]] void fail(std::size_t at, const std::string& problem) const;
  [[nodiscard]] bool later_record_after(std::size_t at) const;

  std::span<const std::byte> file_;
  std::string name_;
  std::uint64_t next_lsn_;
  std::size_t dims_;
  bool last_;
  std::size_t at_ = segment_header_bytes;
};

}  // namespace vindex::server
