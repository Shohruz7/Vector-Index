// Kernel selection (ADR 0002). Selection is a pure function of CPU features, so every branch is
// tested on every machine.
#include <gtest/gtest.h>

#include <cstdlib>

#include "distance/distance.hpp"
#include "distance/kernels.hpp"

namespace {

namespace dist = vindex::distance;
using dist::CpuFeatures;
using dist::Target;

TEST(Dispatch, PicksTheFastestTargetTheCpuSupports) {
  EXPECT_EQ(dist::best_target({}, false), Target::scalar);
  EXPECT_EQ(dist::best_target({.neon = true}, false), Target::neon);
  EXPECT_EQ(dist::best_target({.avx2 = true, .fma = true}, false), Target::avx2);
  EXPECT_EQ(dist::best_target({.avx2 = true, .fma = true, .avx512f = true}, false), Target::avx512);
}

// The AVX-512 table takes its int8 kernels from avx2.cpp.
TEST(Dispatch, Avx512NeedsAvx2AndFma) {
  EXPECT_EQ(dist::best_target({.fma = true, .avx512f = true}, false), Target::scalar);
  EXPECT_EQ(dist::best_target({.avx2 = true, .avx512f = true}, false), Target::scalar);
}

TEST(Dispatch, Avx2WithoutFmaIsScalar) {
  EXPECT_EQ(dist::best_target({.avx2 = true}, false), Target::scalar);
  EXPECT_EQ(dist::best_target({.fma = true}, false), Target::scalar);
}

TEST(Dispatch, ForceScalarWins) {
  const CpuFeatures all{.neon = true, .avx2 = true, .fma = true, .avx512f = true};
  EXPECT_EQ(dist::best_target(all, true), Target::scalar);
}

TEST(Dispatch, ForceScalarValues) {
  EXPECT_FALSE(dist::parse_force_scalar(nullptr));
  EXPECT_FALSE(dist::parse_force_scalar(""));
  EXPECT_FALSE(dist::parse_force_scalar("0"));
  EXPECT_TRUE(dist::parse_force_scalar("1"));
  EXPECT_TRUE(dist::parse_force_scalar("yes"));
}

// CTest runs this twice: as is, and with VINDEX_FORCE_SCALAR=1 (CMakeLists.txt).
TEST(Dispatch, ActiveKernelFollowsCpuAndEnvironment) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): no threads are running
  const bool force = dist::parse_force_scalar(std::getenv("VINDEX_FORCE_SCALAR"));
  const auto* expected = dist::kernels_for(dist::best_target(dist::cpu_features(), force));
  ASSERT_NE(expected, nullptr);
  EXPECT_STREQ(dist::active_kernel(), expected->name);
  if (force) {
    EXPECT_STREQ(dist::active_kernel(), "scalar");
  }
}

TEST(Dispatch, ScalarIsAlwaysAvailable) {
  ASSERT_NE(dist::kernels_for(Target::scalar), nullptr);
  EXPECT_STREQ(dist::kernels_for(Target::scalar)->name, "scalar");
}

}  // namespace
