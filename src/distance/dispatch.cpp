// Runtime dispatch (ADR 0002): picks the kernels once, on the first distance.
#include <array>
#include <cassert>
#include <cstdlib>
#include <string_view>
#include <utility>

#include "distance/distance.hpp"
#include "distance/kernels.hpp"

namespace vindex::distance {

namespace {

constexpr std::array<std::pair<Target, std::string_view>, 4> target_names{{
    {Target::scalar, "scalar"},
    {Target::neon, "neon"},
    {Target::avx2, "avx2"},
    {Target::avx512, "avx512"},
}};

const Kernels* choose() noexcept {
  // NOLINTBEGIN(concurrency-mt-unsafe): runs once, while active()'s static is initialised
  const bool force = parse_force_scalar(std::getenv("VINDEX_FORCE_SCALAR"));
  const char* const wanted = std::getenv("VINDEX_KERNEL");
  // NOLINTEND(concurrency-mt-unsafe)
  return kernels_for(select_target(cpu_features(), force, wanted));
}

const Kernels& active() noexcept {
  static const Kernels* const chosen = choose();
  return *chosen;
}

}  // namespace

CpuFeatures cpu_features() noexcept {
#ifdef __aarch64__
  return {.neon = true};
#elif defined(__x86_64__)
  // These also check that the OS saves the wider registers.
  CpuFeatures cpu;
  cpu.avx2 = __builtin_cpu_supports("avx2");
  cpu.fma = __builtin_cpu_supports("fma");
  cpu.avx512f = __builtin_cpu_supports("avx512f");
  return cpu;
#else
  return {};
#endif
}

bool can_run(Target target, CpuFeatures cpu) noexcept {
  switch (target) {
    case Target::scalar:
      return true;
    case Target::neon:
      return cpu.neon;
    case Target::avx2:
      return cpu.avx2 && cpu.fma;
    case Target::avx512:
      return cpu.avx512f && cpu.avx2 && cpu.fma;  // its int8 kernels are AVX2's
  }
  return false;
}

Target best_target(CpuFeatures cpu, bool force_scalar) noexcept {
  if (!force_scalar) {
    for (const Target t : {Target::avx512, Target::avx2, Target::neon}) {
      if (can_run(t, cpu)) {
        return t;
      }
    }
  }
  return Target::scalar;
}

Target select_target(CpuFeatures cpu, bool force_scalar, const char* wanted) noexcept {
  if (!force_scalar && wanted != nullptr) {
    const std::string_view name(wanted);
    for (const auto& [target, target_name] : target_names) {
      if (name == target_name && can_run(target, cpu)) {
        return target;
      }
    }
  }
  return best_target(cpu, force_scalar);
}

bool parse_force_scalar(const char* value) noexcept {
  return value != nullptr && !std::string_view(value).empty() && std::string_view(value) != "0";
}

const Kernels* kernels_for(Target target) noexcept {
  if (!can_run(target, cpu_features())) {
    return nullptr;
  }
  switch (target) {
    case Target::scalar:
      return &scalar_kernels;
#ifdef __aarch64__
    case Target::neon:
      return &neon_kernels;
#endif
#ifdef __x86_64__
    case Target::avx2:
      return &avx2_kernels;
    case Target::avx512:
      return &avx512_kernels;
#endif
    default:
      return nullptr;
  }
}

const char* active_kernel() noexcept { return active().name; }

float l2_sq(std::span<const float> a, std::span<const float> b) noexcept {
  assert(a.size() == b.size());
  return active().l2_sq(a.data(), b.data(), a.size());
}

float dot(std::span<const float> a, std::span<const float> b) noexcept {
  assert(a.size() == b.size());
  return active().dot(a.data(), b.data(), a.size());
}

std::int32_t l2_sq(std::span<const std::int8_t> a, std::span<const std::int8_t> b) noexcept {
  assert(a.size() == b.size() && a.size() <= max_i8_dims);
  return active().l2_sq_i8(a.data(), b.data(), a.size());
}

std::int32_t dot(std::span<const std::int8_t> a, std::span<const std::int8_t> b) noexcept {
  assert(a.size() == b.size() && a.size() <= max_i8_dims);
  return active().dot_i8(a.data(), b.data(), a.size());
}

float distance(Metric metric, std::span<const std::int8_t> a,
               std::span<const std::int8_t> b) noexcept {
  if (metric == Metric::l2) {
    return static_cast<float>(l2_sq(a, b));
  }
  return -static_cast<float>(dot(a, b));
}

}  // namespace vindex::distance
