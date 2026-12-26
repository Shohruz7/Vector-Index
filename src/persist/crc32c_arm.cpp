// crc32c() with the ARMv8 CRC32 extension, compiled with -march=armv8-a+crc. See crc32c_kernels.hpp
// for the include rules.
#include "persist/crc32c_kernels.hpp"

#ifdef __aarch64__

#include <arm_acle.h>

#include <cstring>

namespace vindex::persist {

// SAFETY: the caller passes a pointer to at least n readable bytes. Eight bytes at offset i are
// read only when i + 8 <= n, and memcpy has no alignment requirement.
std::uint32_t crc32c_arm(const std::byte* bytes, std::size_t n, std::uint32_t crc) noexcept {
  std::size_t i = 0;
  for (; i + 8 <= n; i += 8) {
    std::uint64_t word = 0;
    std::memcpy(&word, bytes + i, sizeof(word));
    crc = __crc32cd(crc, word);
  }
  for (; i < n; ++i) {
    crc = __crc32cb(crc, static_cast<unsigned char>(bytes[i]));
  }
  return crc;
}

}  // namespace vindex::persist

#endif
