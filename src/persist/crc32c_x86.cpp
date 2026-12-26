// crc32c() with SSE4.2, compiled with -msse4.2. See crc32c_kernels.hpp for the include rules.
#include "persist/crc32c_kernels.hpp"

#ifdef __x86_64__

#include <nmmintrin.h>

#include <cstring>

namespace vindex::persist {

// SAFETY: the caller passes a pointer to at least n readable bytes. Eight bytes at offset i are
// read only when i + 8 <= n, and memcpy has no alignment requirement.
std::uint32_t crc32c_x86(const std::byte* bytes, std::size_t n, std::uint32_t crc) noexcept {
  std::uint64_t state = crc;
  std::size_t i = 0;
  for (; i + 8 <= n; i += 8) {
    std::uint64_t word = 0;
    std::memcpy(&word, bytes + i, sizeof(word));
    state = _mm_crc32_u64(state, word);
  }
  crc = static_cast<std::uint32_t>(state);
  for (; i < n; ++i) {
    crc = _mm_crc32_u8(crc, static_cast<unsigned char>(bytes[i]));
  }
  return crc;
}

}  // namespace vindex::persist

#endif
