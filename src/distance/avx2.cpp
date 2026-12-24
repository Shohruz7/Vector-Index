// AVX2 + FMA kernels, compiled with -mavx2 -mfma. See kernels.hpp for the include rules.
#include "distance/kernels.hpp"

#ifdef __x86_64__

#include <immintrin.h>

namespace vindex::distance {

namespace {

float sum_lanes(__m256 v) noexcept {
  const __m128 four = _mm_add_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1));
  const __m128 two = _mm_add_ps(four, _mm_movehl_ps(four, four));
  return _mm_cvtss_f32(_mm_add_ss(two, _mm_movehdup_ps(two)));
}

// SAFETY (both kernels): the caller passes two pointers to at least n readable floats. A load of w
// lanes at offset i happens only when i + w <= n, so nothing past n is read; loadu has no
// alignment requirement.
//
// Four accumulators let the CPU overlap additions instead of waiting for each one to finish.
float avx2_l2_sq(const float* a, const float* b, std::size_t n) noexcept {
  __m256 s0 = _mm256_setzero_ps();
  __m256 s1 = s0;
  __m256 s2 = s0;
  __m256 s3 = s0;
  std::size_t i = 0;
  for (; i + 32 <= n; i += 32) {
    const __m256 d0 = _mm256_sub_ps(_mm256_loadu_ps(a + i), _mm256_loadu_ps(b + i));
    const __m256 d1 = _mm256_sub_ps(_mm256_loadu_ps(a + i + 8), _mm256_loadu_ps(b + i + 8));
    const __m256 d2 = _mm256_sub_ps(_mm256_loadu_ps(a + i + 16), _mm256_loadu_ps(b + i + 16));
    const __m256 d3 = _mm256_sub_ps(_mm256_loadu_ps(a + i + 24), _mm256_loadu_ps(b + i + 24));
    s0 = _mm256_fmadd_ps(d0, d0, s0);
    s1 = _mm256_fmadd_ps(d1, d1, s1);
    s2 = _mm256_fmadd_ps(d2, d2, s2);
    s3 = _mm256_fmadd_ps(d3, d3, s3);
  }
  for (; i + 8 <= n; i += 8) {
    const __m256 d = _mm256_sub_ps(_mm256_loadu_ps(a + i), _mm256_loadu_ps(b + i));
    s0 = _mm256_fmadd_ps(d, d, s0);
  }
  float sum = sum_lanes(_mm256_add_ps(_mm256_add_ps(s0, s1), _mm256_add_ps(s2, s3)));
  for (; i < n; ++i) {
    const float d = a[i] - b[i];
    sum += d * d;
  }
  return sum;
}

float avx2_dot(const float* a, const float* b, std::size_t n) noexcept {
  __m256 s0 = _mm256_setzero_ps();
  __m256 s1 = s0;
  __m256 s2 = s0;
  __m256 s3 = s0;
  std::size_t i = 0;
  for (; i + 32 <= n; i += 32) {
    s0 = _mm256_fmadd_ps(_mm256_loadu_ps(a + i), _mm256_loadu_ps(b + i), s0);
    s1 = _mm256_fmadd_ps(_mm256_loadu_ps(a + i + 8), _mm256_loadu_ps(b + i + 8), s1);
    s2 = _mm256_fmadd_ps(_mm256_loadu_ps(a + i + 16), _mm256_loadu_ps(b + i + 16), s2);
    s3 = _mm256_fmadd_ps(_mm256_loadu_ps(a + i + 24), _mm256_loadu_ps(b + i + 24), s3);
  }
  for (; i + 8 <= n; i += 8) {
    s0 = _mm256_fmadd_ps(_mm256_loadu_ps(a + i), _mm256_loadu_ps(b + i), s0);
  }
  float sum = sum_lanes(_mm256_add_ps(_mm256_add_ps(s0, s1), _mm256_add_ps(s2, s3)));
  for (; i < n; ++i) {
    sum += a[i] * b[i];
  }
  return sum;
}

// SAFETY (int8 helpers and kernels): the caller passes two pointers to at least n readable codes. A
// load of 16 codes at offset i happens only when i + 16 <= n. loadu has no alignment requirement.
//
// Codes are widened to 16 bits, where differences and products can't overflow, and madd adds the
// products in pairs into 32-bit lanes. _mm256_maddubs_epi16 would avoid widening but saturates.
__m256i widen(const std::int8_t* p) noexcept {
  // SAFETY: an unaligned load of the 16 bytes at p, see above.
  return _mm256_cvtepi8_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p)));
}

__m256i squared_diff(const std::int8_t* a, const std::int8_t* b) noexcept {
  const __m256i d = _mm256_sub_epi16(widen(a), widen(b));
  return _mm256_madd_epi16(d, d);
}

__m256i product(const std::int8_t* a, const std::int8_t* b) noexcept {
  return _mm256_madd_epi16(widen(a), widen(b));
}

std::int32_t sum_lanes_i32(__m256i v) noexcept {
  const __m128i four = _mm_add_epi32(_mm256_castsi256_si128(v), _mm256_extracti128_si256(v, 1));
  const __m128i two = _mm_add_epi32(four, _mm_unpackhi_epi64(four, four));
  return _mm_cvtsi128_si32(_mm_add_epi32(two, _mm_shuffle_epi32(two, 1)));
}

}  // namespace

std::int32_t avx2_l2_sq_i8(const std::int8_t* a, const std::int8_t* b, std::size_t n) noexcept {
  __m256i s0 = _mm256_setzero_si256();
  __m256i s1 = s0;
  __m256i s2 = s0;
  __m256i s3 = s0;
  std::size_t i = 0;
  for (; i + 64 <= n; i += 64) {
    s0 = _mm256_add_epi32(s0, squared_diff(a + i, b + i));
    s1 = _mm256_add_epi32(s1, squared_diff(a + i + 16, b + i + 16));
    s2 = _mm256_add_epi32(s2, squared_diff(a + i + 32, b + i + 32));
    s3 = _mm256_add_epi32(s3, squared_diff(a + i + 48, b + i + 48));
  }
  for (; i + 16 <= n; i += 16) {
    s0 = _mm256_add_epi32(s0, squared_diff(a + i, b + i));
  }
  std::int32_t sum =
      sum_lanes_i32(_mm256_add_epi32(_mm256_add_epi32(s0, s1), _mm256_add_epi32(s2, s3)));
  for (; i < n; ++i) {
    const std::int32_t d = std::int32_t{a[i]} - std::int32_t{b[i]};
    sum += d * d;
  }
  return sum;
}

std::int32_t avx2_dot_i8(const std::int8_t* a, const std::int8_t* b, std::size_t n) noexcept {
  __m256i s0 = _mm256_setzero_si256();
  __m256i s1 = s0;
  __m256i s2 = s0;
  __m256i s3 = s0;
  std::size_t i = 0;
  for (; i + 64 <= n; i += 64) {
    s0 = _mm256_add_epi32(s0, product(a + i, b + i));
    s1 = _mm256_add_epi32(s1, product(a + i + 16, b + i + 16));
    s2 = _mm256_add_epi32(s2, product(a + i + 32, b + i + 32));
    s3 = _mm256_add_epi32(s3, product(a + i + 48, b + i + 48));
  }
  for (; i + 16 <= n; i += 16) {
    s0 = _mm256_add_epi32(s0, product(a + i, b + i));
  }
  std::int32_t sum =
      sum_lanes_i32(_mm256_add_epi32(_mm256_add_epi32(s0, s1), _mm256_add_epi32(s2, s3)));
  for (; i < n; ++i) {
    sum += std::int32_t{a[i]} * std::int32_t{b[i]};
  }
  return sum;
}

const Kernels avx2_kernels{.name = "avx2",
                           .l2_sq = avx2_l2_sq,
                           .dot = avx2_dot,
                           .l2_sq_i8 = avx2_l2_sq_i8,
                           .dot_i8 = avx2_dot_i8};

}  // namespace vindex::distance

#endif
