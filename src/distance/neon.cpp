// NEON kernels (baseline on aarch64, so no special flags). See kernels.hpp for the include rules.
#include "distance/kernels.hpp"

#ifdef __aarch64__

#include <arm_neon.h>

namespace vindex::distance {

namespace {

// SAFETY (both kernels): the caller passes two pointers to at least n readable floats. A load of w
// lanes at offset i happens only when i + w <= n, so nothing past n is read; vld1q_f32 has no
// alignment requirement.
//
// Four accumulators let the CPU overlap additions instead of waiting for each one to finish.
float neon_l2_sq(const float* a, const float* b, std::size_t n) noexcept {
  float32x4_t s0 = vdupq_n_f32(0.0F);
  float32x4_t s1 = s0;
  float32x4_t s2 = s0;
  float32x4_t s3 = s0;
  std::size_t i = 0;
  for (; i + 16 <= n; i += 16) {
    const float32x4_t d0 = vsubq_f32(vld1q_f32(a + i), vld1q_f32(b + i));
    const float32x4_t d1 = vsubq_f32(vld1q_f32(a + i + 4), vld1q_f32(b + i + 4));
    const float32x4_t d2 = vsubq_f32(vld1q_f32(a + i + 8), vld1q_f32(b + i + 8));
    const float32x4_t d3 = vsubq_f32(vld1q_f32(a + i + 12), vld1q_f32(b + i + 12));
    s0 = vfmaq_f32(s0, d0, d0);
    s1 = vfmaq_f32(s1, d1, d1);
    s2 = vfmaq_f32(s2, d2, d2);
    s3 = vfmaq_f32(s3, d3, d3);
  }
  for (; i + 4 <= n; i += 4) {
    const float32x4_t d = vsubq_f32(vld1q_f32(a + i), vld1q_f32(b + i));
    s0 = vfmaq_f32(s0, d, d);
  }
  float sum = vaddvq_f32(vaddq_f32(vaddq_f32(s0, s1), vaddq_f32(s2, s3)));
  for (; i < n; ++i) {
    const float d = a[i] - b[i];
    sum += d * d;
  }
  return sum;
}

float neon_dot(const float* a, const float* b, std::size_t n) noexcept {
  float32x4_t s0 = vdupq_n_f32(0.0F);
  float32x4_t s1 = s0;
  float32x4_t s2 = s0;
  float32x4_t s3 = s0;
  std::size_t i = 0;
  for (; i + 16 <= n; i += 16) {
    s0 = vfmaq_f32(s0, vld1q_f32(a + i), vld1q_f32(b + i));
    s1 = vfmaq_f32(s1, vld1q_f32(a + i + 4), vld1q_f32(b + i + 4));
    s2 = vfmaq_f32(s2, vld1q_f32(a + i + 8), vld1q_f32(b + i + 8));
    s3 = vfmaq_f32(s3, vld1q_f32(a + i + 12), vld1q_f32(b + i + 12));
  }
  for (; i + 4 <= n; i += 4) {
    s0 = vfmaq_f32(s0, vld1q_f32(a + i), vld1q_f32(b + i));
  }
  float sum = vaddvq_f32(vaddq_f32(vaddq_f32(s0, s1), vaddq_f32(s2, s3)));
  for (; i < n; ++i) {
    sum += a[i] * b[i];
  }
  return sum;
}

// SAFETY (both int8 kernels): the caller passes two pointers to at least n readable codes. A load
// of 16 codes at offset i happens only when i + 16 <= n. vld1q_s8 has no alignment requirement.
//
// |a - b| <= 254 fits in u8 and its square in u16; a product of two codes fits in s16. vpadal adds
// those in pairs into 32-bit lanes.
uint32x4_t add_squared_diff(uint32x4_t sum, const std::int8_t* a, const std::int8_t* b) noexcept {
  const uint8x16_t d = vreinterpretq_u8_s8(vabdq_s8(vld1q_s8(a), vld1q_s8(b)));
  sum = vpadalq_u16(sum, vmull_u8(vget_low_u8(d), vget_low_u8(d)));
  return vpadalq_u16(sum, vmull_high_u8(d, d));
}

int32x4_t add_product(int32x4_t sum, const std::int8_t* a, const std::int8_t* b) noexcept {
  const int8x16_t x = vld1q_s8(a);
  const int8x16_t y = vld1q_s8(b);
  sum = vpadalq_s16(sum, vmull_s8(vget_low_s8(x), vget_low_s8(y)));
  return vpadalq_s16(sum, vmull_high_s8(x, y));
}

std::int32_t neon_l2_sq_i8(const std::int8_t* a, const std::int8_t* b, std::size_t n) noexcept {
  uint32x4_t s0 = vdupq_n_u32(0);
  uint32x4_t s1 = s0;
  std::size_t i = 0;
  for (; i + 32 <= n; i += 32) {
    s0 = add_squared_diff(s0, a + i, b + i);
    s1 = add_squared_diff(s1, a + i + 16, b + i + 16);
  }
  if (i + 16 <= n) {
    s0 = add_squared_diff(s0, a + i, b + i);
    i += 16;
  }
  // The total is at most INT32_MAX (max_i8_dims), so the unsigned lanes can't wrap.
  auto sum = static_cast<std::int32_t>(vaddvq_u32(vaddq_u32(s0, s1)));
  for (; i < n; ++i) {
    const std::int32_t d = std::int32_t{a[i]} - std::int32_t{b[i]};
    sum += d * d;
  }
  return sum;
}

std::int32_t neon_dot_i8(const std::int8_t* a, const std::int8_t* b, std::size_t n) noexcept {
  int32x4_t s0 = vdupq_n_s32(0);
  int32x4_t s1 = s0;
  std::size_t i = 0;
  for (; i + 32 <= n; i += 32) {
    s0 = add_product(s0, a + i, b + i);
    s1 = add_product(s1, a + i + 16, b + i + 16);
  }
  if (i + 16 <= n) {
    s0 = add_product(s0, a + i, b + i);
    i += 16;
  }
  std::int32_t sum = vaddvq_s32(vaddq_s32(s0, s1));
  for (; i < n; ++i) {
    sum += std::int32_t{a[i]} * std::int32_t{b[i]};
  }
  return sum;
}

}  // namespace

const Kernels neon_kernels{.name = "neon",
                           .l2_sq = neon_l2_sq,
                           .dot = neon_dot,
                           .l2_sq_i8 = neon_l2_sq_i8,
                           .dot_i8 = neon_dot_i8};

}  // namespace vindex::distance

#endif
