#pragma once

// Kernel tables and target selection (ADR 0002).
//
// The SIMD files are compiled with -mavx2 / -mavx512f and include this header, so it must not
// define inline or template functions, nor include anything that does: the linker may keep the
// AVX copy for the whole program, which then crashes on an older CPU.

#include <cstddef>
#include <cstdint>

namespace vindex::distance {

/// Reads exactly n floats from each pointer; no alignment requirement.
using KernelFn = float (*)(const float* a, const float* b, std::size_t n) noexcept;

/// Reads exactly n codes from each pointer; no alignment requirement. Preconditions: every code is
/// in [-127, 127] and n <= max_i8_dims, so the sum fits in int32.
using KernelI8Fn = std::int32_t (*)(const std::int8_t* a, const std::int8_t* b,
                                    std::size_t n) noexcept;

/// n * 254^2 <= 2^31 - 1.
inline constexpr std::size_t max_i8_dims = 33'286;

struct Kernels {
  const char* name;
  KernelFn l2_sq;
  KernelFn dot;
  KernelI8Fn l2_sq_i8;
  KernelI8Fn dot_i8;
};

#ifdef __x86_64__
// Also used by the AVX-512 table: a 16-bit multiply-add there would need AVX-512BW (ADR 0002).
std::int32_t avx2_l2_sq_i8(const std::int8_t* a, const std::int8_t* b, std::size_t n) noexcept;
std::int32_t avx2_dot_i8(const std::int8_t* a, const std::int8_t* b, std::size_t n) noexcept;
#endif

extern const Kernels scalar_kernels;
extern const Kernels neon_kernels;    // defined on aarch64 only
extern const Kernels avx2_kernels;    // defined on x86-64 only
extern const Kernels avx512_kernels;  // defined on x86-64 only

enum class Target : std::uint8_t { scalar, neon, avx2, avx512 };

struct CpuFeatures {
  bool neon = false;
  bool avx2 = false;
  bool fma = false;
  bool avx512f = false;
};

/// What the running CPU (and its OS) supports.
[[nodiscard]] CpuFeatures cpu_features() noexcept;

/// True if a CPU with these features can run `target`.
[[nodiscard]] bool can_run(Target target, CpuFeatures cpu) noexcept;

/// The fastest target a CPU with these features can run, or scalar if forced.
[[nodiscard]] Target best_target(CpuFeatures cpu, bool force_scalar) noexcept;

/// The target named `wanted` (VINDEX_KERNEL: "scalar", "neon", "avx2" or "avx512") if this CPU can
/// run it; otherwise, or if scalar is forced, best_target().
[[nodiscard]] Target select_target(CpuFeatures cpu, bool force_scalar, const char* wanted) noexcept;

/// Meaning of VINDEX_FORCE_SCALAR's value: on unless unset (nullptr), empty or "0".
[[nodiscard]] bool parse_force_scalar(const char* value) noexcept;

/// The kernels for `target`, or nullptr if this build or CPU can't run them.
[[nodiscard]] const Kernels* kernels_for(Target target) noexcept;

}  // namespace vindex::distance
