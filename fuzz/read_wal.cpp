// libFuzzer target for SegmentReader (ADR 0015). Each input is read as it is, and once more with
// correct checksums, because almost no changed input would get past them. Sanitizers are the
// oracle, and a record that was read must encode to the bytes it came from.
//
// Seeds: fuzz/wal_seeds/. To run it, see .github/workflows/nightly.yml. In normal builds,
// fuzz/replay_main.cpp runs the seeds through this function as a test.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <vector>

#include "persist/crc32c.hpp"
#include "persist/format.hpp"
#include "vindex/error.hpp"
#include "wal_format.hpp"

namespace {

using vindex::persist::crc32c;
using vindex::persist::get;
using vindex::persist::put;
using vindex::server::record_header_bytes;
using vindex::server::segment_header_bytes;

constexpr std::size_t dims = 2;  // of the seeds

void restamp(std::span<std::byte> file) {
  if (file.size() < segment_header_bytes) {
    return;
  }
  put(file, 20, crc32c(file.first(20)));
  file = file.subspan(segment_header_bytes);
  while (file.size() >= record_header_bytes) {
    const std::size_t length = get<std::uint32_t>(file, 0);
    const auto rest = file.subspan(record_header_bytes);
    if (length <= rest.size()) {
      put(file, 16, crc32c(rest.first(length)));
    }
    put(file, 20, crc32c(file.first(20)));
    file = rest.subspan(std::min(length, rest.size()));
  }
}

void read(std::span<const std::byte> file, bool last) {
  const auto first = file.size() < segment_header_bytes ? 0 : get<std::uint64_t>(file, 8);
  try {
    vindex::server::SegmentReader reader(file, "wal", first, dims, last);
    std::size_t start = reader.valid_bytes();
    while (const auto record = reader.next()) {
      const auto payload =
          file.subspan(start, reader.valid_bytes() - start).subspan(record_header_bytes);
      // Without points the number of dims is not kept.
      const auto again = vindex::server::encode_payload(record->request);
      if (!std::ranges::equal(again, payload) && again.size() != 8) {
        std::abort();
      }
      start = reader.valid_bytes();
    }
    if (!last && reader.torn_bytes() != 0) {
      std::abort();
    }
  } catch (const vindex::FormatError&) {  // the expected answer to a damaged file
    return;
  }
}

}  // namespace

// NOLINTNEXTLINE(readability-identifier-naming): libFuzzer's name
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);
// NOLINTNEXTLINE(readability-identifier-naming): libFuzzer's name
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const auto input = std::as_bytes(std::span(data, size));
  std::vector<std::byte> file(input.begin(), input.end());
  for (const bool last : {true, false}) {
    read(file, last);
  }
  restamp(file);
  for (const bool last : {true, false}) {
    read(file, last);
  }
  return 0;
}
