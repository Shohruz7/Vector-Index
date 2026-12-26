// CRC-32C against published values (RFC 3720, appendix B.4), and its versions against each other.
#include "persist/crc32c.hpp"

#include <gtest/gtest.h>
#include <rapidcheck/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string_view>
#include <vector>

#include "distance/kernels.hpp"
#include "persist/crc32c_kernels.hpp"

namespace {

using vindex::persist::crc32c;
using vindex::persist::crc32c_active;
using vindex::persist::crc32c_hardware;
using vindex::persist::crc32c_tables;
using vindex::persist::Crc32cFn;

TEST(Crc32c, MatchesPublishedValues) {
  constexpr std::string_view digits = "123456789";
  EXPECT_EQ(crc32c(std::as_bytes(std::span(digits))), 0xE3069283U);
  EXPECT_EQ(crc32c({}), 0U);

  std::vector<std::byte> bytes(32, std::byte{0});
  EXPECT_EQ(crc32c(bytes), 0x8A9136AAU);
  bytes.assign(32, std::byte{0xFF});
  EXPECT_EQ(crc32c(bytes), 0x62A8AB43U);
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    bytes[i] = static_cast<std::byte>(i);
  }
  EXPECT_EQ(crc32c(bytes), 0x46DD794EU);
}

TEST(Crc32c, PiecesGiveTheSameResultAsTheWhole) {
  std::vector<std::byte> bytes(50);
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    bytes[i] = static_cast<std::byte>((i * 37) + 11);
  }
  const std::span<const std::byte> all(bytes);
  for (std::size_t cut = 0; cut <= all.size(); ++cut) {
    EXPECT_EQ(crc32c(all.subspan(cut), crc32c(all.first(cut))), crc32c(all)) << "cut at " << cut;
  }
}

// ---- the versions behind crc32c() ----

/// The definition, one bit at a time.
std::uint32_t bit_by_bit(std::span<const std::byte> bytes, std::uint32_t crc) {
  for (const std::byte b : bytes) {
    crc ^= std::to_integer<std::uint32_t>(b);
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1U) ^ ((crc & 1U) != 0 ? 0x82F63B78U : 0U);
    }
  }
  return crc;
}

std::vector<Crc32cFn> versions() {
  std::vector<Crc32cFn> out{crc32c_tables};
  if (const Crc32cFn hardware = crc32c_hardware()) {
    out.push_back(hardware);
  }
  return out;
}

// The results are the same either way, so only this notices a wrong choice. ctest also runs it with
// VINDEX_FORCE_SCALAR=1.
TEST(Crc32cKernels, TheActiveVersionFollowsCpuAndEnvironment) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): no threads are running
  const char* const forced = std::getenv("VINDEX_FORCE_SCALAR");
  const bool tables = vindex::distance::parse_force_scalar(forced) || crc32c_hardware() == nullptr;
  EXPECT_EQ(crc32c_active(), tables ? crc32c_tables : crc32c_hardware());
}

// Every CPU in CI and on the benchmark machines has the instructions.
TEST(Crc32cKernels, ThisCpuHasTheInstructions) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): no threads are running
  if (std::getenv("VINDEX_REQUIRE_KERNELS") == nullptr && crc32c_hardware() == nullptr) {
    GTEST_SKIP() << "this CPU has no CRC-32C instructions";
  }
  EXPECT_NE(crc32c_hardware(), nullptr);
}

// Each buffer is exactly as long as the input, so AddressSanitizer sees a read past its end.
TEST(Crc32cKernels, EveryLengthAndStartOffset) {
  for (std::size_t offset = 0; offset < 9; ++offset) {
    for (std::size_t n = 0; n <= 80; ++n) {
      std::vector<std::byte> bytes(offset + n);
      for (std::size_t i = 0; i < bytes.size(); ++i) {
        bytes[i] = static_cast<std::byte>((i * 151) + n);
      }
      const auto input = std::span<const std::byte>(bytes).subspan(offset);
      for (const Crc32cFn version : versions()) {
        ASSERT_EQ(version(input.data(), n, ~0U), bit_by_bit(input, ~0U))
            << n << " bytes from offset " << offset;
      }
    }
  }
}

RC_GTEST_PROP(Crc32cKernels, AgreeOnRandomBytesInAnyPieces, ()) {
  const auto n = *rc::gen::inRange<std::size_t>(0, 5000);
  const auto raw =
      *rc::gen::container<std::vector<std::uint8_t>>(n, rc::gen::arbitrary<std::uint8_t>());
  const auto start = *rc::gen::arbitrary<std::uint32_t>();
  const auto cut = *rc::gen::inRange<std::size_t>(0, n + 1);
  const auto bytes = std::as_bytes(std::span(raw));
  const std::uint32_t expected = bit_by_bit(bytes, start);
  for (const Crc32cFn version : versions()) {
    RC_ASSERT(version(bytes.data(), n, start) == expected);
    const auto rest = bytes.subspan(cut);
    RC_ASSERT(version(rest.data(), rest.size(), version(bytes.data(), cut, start)) == expected);
  }
}

}  // namespace
