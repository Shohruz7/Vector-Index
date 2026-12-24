// AVX-512F kernels, compiled with -mavx512f. See kernels.hpp for the include rules.
#include "distance/kernels.hpp"

#ifdef __x86_64__

#include <immintrin.h>

namespace vindex::distance {

namespace {

/// Mask selecting the first `count` lanes. Precondition: count < 16.
__mmask16 first_lanes(std::size_t count) noexcept {
  return static_cast<__mmask16>((1U << count) - 1U);
}

// SAFETY (both kernels): the caller passes two pointers to at least n readable floats. A full load
// at offset i happens only when i + 16 <= n. The last load is masked to the n - i < 16 floats that
// remain, and masked-out lanes are not read. loadu has no alignment requirement.
//
// Four accumulators let the CPU overlap additions instead of waiting for each one to finish.
float avx512_l2_sq(const float* a, const float* b, std::size_t n) noexcept {
  __m512 s0 = _mm512_setzero_ps();
  __m512 s1 = s0;
  __m512 s2 = s0;
  __m512 s3 = s0;
  std::size_t i = 0;
  for (; i + 64 <= n; i += 64) {
    const __m512 d0 = _mm512_sub_ps(_mm512_loadu_ps(a + i), _mm512_loadu_ps(b + i));
    const __m512 d1 = _mm512_sub_ps(_mm512_loadu_ps(a + i + 16), _mm512_loadu_ps(b + i + 16));
    const __m512 d2 = _mm512_sub_ps(_mm512_loadu_ps(a + i + 32), _mm512_loadu_ps(b + i + 32));
    const __m512 d3 = _mm512_sub_ps(_mm512_loadu_ps(a + i + 48), _mm512_loadu_ps(b + i + 48));
    s0 = _mm512_fmadd_ps(d0, d0, s0);
    s1 = _mm512_fmadd_ps(d1, d1, s1);
    s2 = _mm512_fmadd_ps(d2, d2, s2);
    s3 = _mm512_fmadd_ps(d3, d3, s3);
  }
  for (; i + 16 <= n; i += 16) {
    const __m512 d = _mm512_sub_ps(_mm512_loadu_ps(a + i), _mm512_loadu_ps(b + i));
    s0 = _mm512_fmadd_ps(d, d, s0);
  }
  if (i < n) {
    const __mmask16 rest = first_lanes(n - i);
    const __m512 d =
        _mm512_sub_ps(_mm512_maskz_loadu_ps(rest, a + i), _mm512_maskz_loadu_ps(rest, b + i));
    s1 = _mm512_fmadd_ps(d, d, s1);
  }
  return _mm512_reduce_add_ps(_mm512_add_ps(_mm512_add_ps(s0, s1), _mm512_add_ps(s2, s3)));
}

float avx512_dot(const float* a, const float* b, std::size_t n) noexcept {
  __m512 s0 = _mm512_setzero_ps();
  __m512 s1 = s0;
  __m512 s2 = s0;
  __m512 s3 = s0;
  std::size_t i = 0;
  for (; i + 64 <= n; i += 64) {
    s0 = _mm512_fmadd_ps(_mm512_loadu_ps(a + i), _mm512_loadu_ps(b + i), s0);
    s1 = _mm512_fmadd_ps(_mm512_loadu_ps(a + i + 16), _mm512_loadu_ps(b + i + 16), s1);
    s2 = _mm512_fmadd_ps(_mm512_loadu_ps(a + i + 32), _mm512_loadu_ps(b + i + 32), s2);
    s3 = _mm512_fmadd_ps(_mm512_loadu_ps(a + i + 48), _mm512_loadu_ps(b + i + 48), s3);
  }
  for (; i + 16 <= n; i += 16) {
    s0 = _mm512_fmadd_ps(_mm512_loadu_ps(a + i), _mm512_loadu_ps(b + i), s0);
  }
  if (i < n) {
    const __mmask16 rest = first_lanes(n - i);
    s1 =
        _mm512_fmadd_ps(_mm512_maskz_loadu_ps(rest, a + i), _mm512_maskz_loadu_ps(rest, b + i), s1);
  }
  return _mm512_reduce_add_ps(_mm512_add_ps(_mm512_add_ps(s0, s1), _mm512_add_ps(s2, s3)));
}

}  // namespace

// The int8 kernels are AVX2's (kernels.hpp); dispatch.cpp only picks this table when AVX2 is there.
const Kernels avx512_kernels{.name = "avx512",
                             .l2_sq = avx512_l2_sq,
                             .dot = avx512_dot,
                             .l2_sq_i8 = avx2_l2_sq_i8,
                             .dot_i8 = avx2_dot_i8};

}  // namespace vindex::distance

#endif
