#include "wal_format.hpp"

#include <algorithm>
#include <cassert>
#include <format>
#include <limits>
#include <string_view>
#include <utility>

#include "index_core.hpp"
#include "persist/crc32c.hpp"
#include "persist/format.hpp"
#include "vindex/error.hpp"
#include "vindex/index.hpp"

namespace vindex::server {

namespace {

using persist::crc32c;
using persist::get;
using persist::put;

constexpr std::array magic{std::byte{'V'}, std::byte{'W'}, std::byte{'A'}, std::byte{'L'}};
constexpr std::uint8_t type_upsert = 1;
constexpr std::uint8_t type_remove = 2;

template <class T>
void add(std::vector<std::byte>& out, T value) {
  const std::size_t at = out.size();
  out.resize(at + sizeof(T));
  put(std::span(out), at, value);
}

void add_string(std::vector<std::byte>& out, std::string_view text) {
  add(out, static_cast<std::uint64_t>(text.size()));
  const auto bytes = std::as_bytes(std::span(text));
  out.insert(out.end(), bytes.begin(), bytes.end());
}

struct RecordHeader {
  std::uint32_t length = 0;
  std::uint8_t type = 0;
  std::uint64_t lsn = 0;
  std::uint32_t payload_crc = 0;
};

/// The header at the start of `bytes`, or nullopt if it is cut off or its checksum is wrong.
std::optional<RecordHeader> read_header(std::span<const std::byte> bytes) {
  if (bytes.size() < record_header_bytes ||
      crc32c(bytes.first(20)) != get<std::uint32_t>(bytes, 20)) {
    return std::nullopt;
  }
  return RecordHeader{.length = get<std::uint32_t>(bytes, 0),
                      .type = get<std::uint8_t>(bytes, 4),
                      .lsn = get<std::uint64_t>(bytes, 8),
                      .payload_crc = get<std::uint32_t>(bytes, 16)};
}

/// The payload of the record at the start of `bytes`, or nullopt if it is cut off or its checksum
/// is wrong.
std::optional<std::span<const std::byte>> read_payload(std::span<const std::byte> bytes,
                                                       const RecordHeader& header) {
  const auto rest = bytes.subspan(record_header_bytes);
  if (header.length > rest.size() || crc32c(rest.first(header.length)) != header.payload_crc) {
    return std::nullopt;
  }
  return rest.first(header.length);
}

/// Decodes a payload. Every length is checked before anything is allocated for it. Throws
/// FormatError with only the problem as its message.
class PayloadReader {
 public:
  PayloadReader(std::span<const std::byte> bytes, std::size_t dims) : bytes_(bytes), dims_(dims) {}

  Upsert upsert() {
    const auto count = number<std::uint32_t>();
    if (const auto dims = number<std::uint32_t>(); dims != dims_) {
      throw FormatError(std::format("vectors have {} dims, expected {}", dims, dims_));
    }
    // An id, a vector and a number of tags each.
    check_count(count, sizeof(std::uint64_t) + (dims_ * sizeof(float)) + sizeof(std::uint32_t));
    Upsert points(count);
    for (Point& p : points) {
      p.id = id();
      p.vector.resize(dims_);
      for (float& x : p.vector) {
        x = number<float>();
      }
      try {
        detail::check_vector(p.vector, dims_, "a stored point");
      } catch (const InvalidArgument& e) {
        throw FormatError(e.what());
      }
      const auto tags = number<std::uint32_t>();
      check_count(tags, (2 * sizeof(std::uint64_t)) + 1);  // key length, kind, value
      p.tags.reserve(tags);
      for (std::uint32_t t = 0; t < tags; ++t) {
        p.tags.push_back(tag());
      }
    }
    return points;
  }

  Remove remove() {
    const auto count = number<std::uint32_t>();
    check_count(count, sizeof(std::uint64_t));
    Remove ids(count);
    for (std::uint64_t& value : ids) {
      value = id();
    }
    return ids;
  }

  void finish() const {
    if (!bytes_.empty()) {
      throw FormatError(
          std::format("{} unexpected bytes at the end of the payload", bytes_.size()));
    }
  }

 private:
  void need(std::uint64_t n) const {
    if (n > bytes_.size()) {
      throw FormatError(
          std::format("the payload is too short: {} bytes left, {} needed", bytes_.size(), n));
    }
  }
  void check_count(std::uint32_t count, std::size_t smallest) const {
    if (count > bytes_.size() / smallest) {
      throw FormatError(std::format("the payload is too short for {} entries", count));
    }
  }
  template <class T>
  T number() {
    need(sizeof(T));
    const T value = get<T>(bytes_, 0);
    bytes_ = bytes_.subspan(sizeof(T));
    return value;
  }
  std::uint64_t id() {
    const auto value = number<std::uint64_t>();
    if (value == no_label) {
      throw FormatError("reserved id");
    }
    return value;
  }
  std::string text() {
    const auto size = number<std::uint64_t>();
    need(size);
    std::string out;
    out.reserve(static_cast<std::size_t>(size));
    for (const std::byte b : bytes_.first(static_cast<std::size_t>(size))) {
      out.push_back(static_cast<char>(b));
    }
    bytes_ = bytes_.subspan(static_cast<std::size_t>(size));
    return out;
  }
  Tag tag() {
    std::string key = text();
    const auto kind = number<std::uint8_t>();
    if (kind > 1) {
      throw FormatError(std::format("unknown kind of tag {}", kind));
    }
    TagValue value = kind == 0 ? TagValue(number<std::uint64_t>()) : TagValue(text());
    return {.key = std::move(key), .value = std::move(value)};
  }

  std::span<const std::byte> bytes_;
  std::size_t dims_;
};

}  // namespace

std::array<std::byte, segment_header_bytes> encode_segment_header(std::uint64_t first_lsn) {
  std::array<std::byte, segment_header_bytes> out{};
  std::ranges::copy(magic, out.begin());
  put(std::span(out), 4, wal_version);
  put(std::span(out), 8, first_lsn);
  put(std::span(out), 20, crc32c(std::span(out).first(20)));
  return out;
}

std::vector<std::byte> encode_payload(const Request& request) {
  std::vector<std::byte> out;
  if (const auto* ids = std::get_if<Remove>(&request)) {
    out.reserve(sizeof(std::uint32_t) + (ids->size() * sizeof(std::uint64_t)));
    add(out, static_cast<std::uint32_t>(ids->size()));
    for (const std::uint64_t id : *ids) {
      add(out, id);
    }
    return out;
  }
  const auto& points = std::get<Upsert>(request);
  const std::size_t dims = points.empty() ? 0 : points.front().vector.size();
  out.reserve(8 + (points.size() * (12 + (dims * sizeof(float)))));  // and the tags
  add(out, static_cast<std::uint32_t>(points.size()));
  add(out, static_cast<std::uint32_t>(dims));
  for (const Point& p : points) {
    assert(p.vector.size() == dims);
    add(out, p.id);
    for (const float x : p.vector) {
      add(out, x);
    }
    add(out, static_cast<std::uint32_t>(p.tags.size()));
    for (const Tag& tag : p.tags) {
      add_string(out, tag.key);
      const auto* text = std::get_if<std::string>(&tag.value);
      add(out, static_cast<std::uint8_t>(text != nullptr ? 1 : 0));
      if (text != nullptr) {
        add_string(out, *text);
      } else {
        add(out, std::get<std::uint64_t>(tag.value));
      }
    }
  }
  return out;
}

void append_record(std::vector<std::byte>& out, std::uint64_t lsn, const Request& request,
                   std::span<const std::byte> payload) {
  assert(payload.size() <= std::numeric_limits<std::uint32_t>::max());
  std::array<std::byte, record_header_bytes> header{};
  put(std::span(header), 0, static_cast<std::uint32_t>(payload.size()));
  put(std::span(header), 4, std::holds_alternative<Upsert>(request) ? type_upsert : type_remove);
  put(std::span(header), 8, lsn);
  put(std::span(header), 16, crc32c(payload));
  put(std::span(header), 20, crc32c(std::span(header).first(20)));
  out.insert(out.end(), header.begin(), header.end());
  out.insert(out.end(), payload.begin(), payload.end());
}

SegmentReader::SegmentReader(std::span<const std::byte> file, std::string name,
                             std::uint64_t first_lsn, std::size_t dims, bool last)
    : file_(file), name_(std::move(name)), next_lsn_(first_lsn), dims_(dims), last_(last) {
  // Magic and version first: a later version may change everything after them.
  if (file_.size() < 8 || !std::ranges::equal(file_.first(4), magic)) {
    fail(0, "not a log segment");
  }
  if (const auto version = get<std::uint32_t>(file_, 4); version != wal_version) {
    fail(4, std::format("version {}, but this program reads version {}", version, wal_version));
  }
  if (file_.size() < segment_header_bytes ||
      crc32c(file_.first(20)) != get<std::uint32_t>(file_, 20)) {
    fail(0, "the header is damaged");
  }
  if (const auto found = get<std::uint64_t>(file_, 8); found != first_lsn) {
    fail(8, std::format("starts at LSN {}, expected {}", found, first_lsn));
  }
}

void SegmentReader::fail(std::size_t at, const std::string& problem) const {
  throw FormatError(std::format("{}: byte {}: {}", name_, at, problem));
}

// After a bad header, nothing says where the next record starts, so this tries every offset.
bool SegmentReader::later_record_after(std::size_t at) const {
  for (std::size_t i = at + 1; i + record_header_bytes <= file_.size(); ++i) {
    const auto bytes = file_.subspan(i);
    // Before the checksum, because it rules out almost every offset at little cost.
    const auto lsn = get<std::uint64_t>(bytes, 8);
    if (lsn <= next_lsn_ || lsn - next_lsn_ > file_.size() / record_header_bytes) {
      continue;
    }
    if (const auto header = read_header(bytes); header && read_payload(bytes, *header)) {
      return true;
    }
  }
  return false;
}

std::optional<Record> SegmentReader::next() {
  if (at_ == file_.size()) {
    return std::nullopt;
  }
  const auto bytes = file_.subspan(at_);
  const auto header = read_header(bytes);
  const auto payload = header ? read_payload(bytes, *header) : std::nullopt;
  if (!payload) {
    if (!last_) {
      fail(at_, std::format("record {} is damaged", next_lsn_));
    }
    if (later_record_after(at_)) {
      fail(at_, std::format("record {} is damaged, and there are records after it", next_lsn_));
    }
    return std::nullopt;
  }
  if (header->lsn != next_lsn_) {
    fail(at_, std::format("record has LSN {}, expected {}", header->lsn, next_lsn_));
  }
  Record record{.lsn = header->lsn, .request = {}};
  try {
    PayloadReader reader(*payload, dims_);
    if (header->type == type_upsert) {
      record.request = reader.upsert();
    } else if (header->type == type_remove) {
      record.request = reader.remove();
    } else {
      throw FormatError(std::format("unknown type {}", header->type));
    }
    reader.finish();
  } catch (const FormatError& e) {
    fail(at_, std::format("record {}: {}", next_lsn_, e.what()));
  }
  at_ += record_header_bytes + payload->size();
  ++next_lsn_;
  return record;
}

}  // namespace vindex::server
