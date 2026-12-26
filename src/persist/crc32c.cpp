#include "persist/crc32c.hpp"

#if defined(__aarch64__) && defined(__linux__)
#include <asm/hwcap.h>
#include <sys/auxv.h>
#endif

#include <array>
#include <cstdlib>

#include "distance/kernels.hpp"
#include "persist/crc32c_kernels.hpp"

namespace vindex::persist {

namespace {

constexpr std::size_t slices = 8;
using Tables = std::array<std::array<std::uint32_t, 256>, slices>;

// tables[0] is the classic byte-at-a-time table; tables[k][b] is the CRC of byte b followed by k
// zero bytes, so eight lookups advance the CRC by eight bytes at once ("slicing by 8").
constexpr Tables make_tables() {
  constexpr std::uint32_t polynomial = 0x82F63B78U;  // 0x1EDC6F41, bit-reversed
  Tables t{};
  for (std::uint32_t b = 0; b < 256; ++b) {
    std::uint32_t crc = b;
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1U) ^ ((crc & 1U) != 0 ? polynomial : 0U);
    }
    t[0][b] = crc;
  }
  for (std::size_t k = 1; k < slices; ++k) {
    for (std::size_t b = 0; b < 256; ++b) {
      t[k][b] = (t[k - 1][b] >> 8U) ^ t[0][t[k - 1][b] & 0xFFU];
    }
  }
  return t;
}

constexpr Tables tables = make_tables();

Crc32cFn choose() noexcept {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): runs once, while crc32c_active()'s static is initialised
  const bool force_tables = distance::parse_force_scalar(std::getenv("VINDEX_FORCE_SCALAR"));
  const Crc32cFn hardware = force_tables ? nullptr : crc32c_hardware();
  return hardware != nullptr ? hardware : crc32c_tables;
}

}  // namespace

std::uint32_t crc32c_tables(const std::byte* bytes, std::size_t n, std::uint32_t crc) noexcept {
  // SAFETY: the caller passes a pointer to at least n readable bytes.
  std::span<const std::byte> left(bytes, n);
  const auto at = [&](std::size_t i) { return std::to_integer<std::uint32_t>(left[i]); };
  while (left.size() >= slices) {
    const std::uint32_t low = crc ^ (at(0) | (at(1) << 8U) | (at(2) << 16U) | (at(3) << 24U));
    crc = tables[7][low & 0xFFU] ^ tables[6][(low >> 8U) & 0xFFU] ^
          tables[5][(low >> 16U) & 0xFFU] ^ tables[4][low >> 24U] ^ tables[3][at(4)] ^
          tables[2][at(5)] ^ tables[1][at(6)] ^ tables[0][at(7)];
    left = left.subspan(slices);
  }
  for (const std::byte b : left) {
    crc = (crc >> 8U) ^ tables[0][(crc ^ std::to_integer<std::uint32_t>(b)) & 0xFFU];
  }
  return crc;
}

Crc32cFn crc32c_hardware() noexcept {
#ifdef __x86_64__
  return __builtin_cpu_supports("sse4.2") ? crc32c_x86 : nullptr;
#elif defined(__aarch64__) && defined(__APPLE__)
  return crc32c_arm;  // every 64-bit Mac with an Apple chip has it
#elif defined(__aarch64__) && defined(__linux__)
  return (::getauxval(AT_HWCAP) & HWCAP_CRC32) != 0 ? crc32c_arm : nullptr;
#else
  return nullptr;
#endif
}

Crc32cFn crc32c_active() noexcept {
  static const Crc32cFn chosen = choose();
  return chosen;
}

std::uint32_t crc32c(std::span<const std::byte> bytes, std::uint32_t crc) noexcept {
  return ~crc32c_active()(bytes.data(), bytes.size(), ~crc);
}

}  // namespace vindex::persist
