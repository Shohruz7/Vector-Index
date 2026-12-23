// Runtime dispatch (ADR 0002): picks the kernels once, on the first distance.
#include <cassert>
#include <cstdlib>
#include <string_view>

#include "distance/distance.hpp"
#include "distance/kernels.hpp"

namespace vindex::distance {

namespace {

const Kernels& active() noexcept {
  static const Kernels& chosen = []() noexcept -> const Kernels& {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read once, inside this static's initialisation
    const bool force = parse_force_scalar(std::getenv("VINDEX_FORCE_SCALAR"));
    const Kernels* best = kernels_for(best_target(cpu_features(), force));
    return best != nullptr ? *best : scalar_kernels;
  }();
  return chosen;
}

}  // namespace

CpuFeatures cpu_features() noexcept {
#ifdef __aarch64__
  return {.neon = true};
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
      return cpu.avx512f;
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

}  // namespace vindex::distance
