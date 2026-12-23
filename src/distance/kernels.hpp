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

struct Kernels {
  const char* name;
  KernelFn l2_sq;
  KernelFn dot;
};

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

/// Meaning of VINDEX_FORCE_SCALAR's value: on unless unset (nullptr), empty or "0".
[[nodiscard]] bool parse_force_scalar(const char* value) noexcept;

/// The kernels for `target`, or nullptr if this build or CPU can't run them.
[[nodiscard]] const Kernels* kernels_for(Target target) noexcept;

}  // namespace vindex::distance
