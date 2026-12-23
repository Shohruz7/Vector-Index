// Kernel selection (ADR 0002). Selection is a pure function of CPU features, so every branch is
// tested on every machine.
#include <gtest/gtest.h>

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

TEST(Dispatch, ScalarIsAlwaysAvailable) {
  ASSERT_NE(dist::kernels_for(Target::scalar), nullptr);
  EXPECT_STREQ(dist::kernels_for(Target::scalar)->name, "scalar");
}

}  // namespace
