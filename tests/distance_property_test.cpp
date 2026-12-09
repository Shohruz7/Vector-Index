// Property tests: scalar distance kernels vs. a double-precision reference (SPEC §6.2, M1).
//
// Tolerances:
//  - L2²: relative error <= 1e-5. All terms are non-negative, so relative error is well defined.
//  - dot / cosine: |f - ref| <= 1e-5 * Σ|aᵢbᵢ|. With mixed signs the true result can cancel to
//    (near) zero while every term is large, so plain relative error is unbounded for *any*
//    float implementation. Bounding by Σ|aᵢbᵢ| (the condition of the sum) is the honest form of
//    "relative 1e-5".
#include <gtest/gtest.h>
// rapidcheck/gtest.h requires gtest.h first.
#include <rapidcheck/gtest.h>

#include <cmath>
#include <cstddef>
#include <span>
#include <utility>
#include <vector>

#include "distance/distance.hpp"
#include "vindex/error.hpp"
#include "vindex/metric.hpp"

namespace {

namespace dist = vindex::distance;
using vindex::Metric;

constexpr double tolerance = 1e-5;
constexpr std::size_t max_dims = 1024;

using VecPair = std::pair<std::vector<float>, std::vector<float>>;

// Values in [-1000, 1000] with a resolution of 1e-3.
rc::Gen<float> gen_value() {
  return rc::gen::map(rc::gen::inRange(-1'000'000, 1'000'001),
                      [](int v) { return static_cast<float>(v) / 1000.0F; });
}

// Two vectors of the same random length in [1, max_dims].
rc::Gen<VecPair> gen_pair() {
  return rc::gen::mapcat(rc::gen::inRange<std::size_t>(1, max_dims + 1), [](std::size_t n) {
    return rc::gen::pair(rc::gen::container<std::vector<float>>(n, gen_value()),
                         rc::gen::container<std::vector<float>>(n, gen_value()));
  });
}

double ref_l2_sq(std::span<const float> a, std::span<const float> b) {
  double s = 0.0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    const double d = static_cast<double>(a[i]) - static_cast<double>(b[i]);
    s += d * d;
  }
  return s;
}

double ref_dot(std::span<const float> a, std::span<const float> b) {
  double s = 0.0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    s += static_cast<double>(a[i]) * static_cast<double>(b[i]);
  }
  return s;
}

double ref_abs_dot(std::span<const float> a, std::span<const float> b) {
  double s = 0.0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    s += std::abs(static_cast<double>(a[i]) * static_cast<double>(b[i]));
  }
  return s;
}

double ref_norm(std::span<const float> a) { return std::sqrt(ref_dot(a, a)); }

RC_GTEST_PROP(DistanceProperty, L2SqMatchesDoubleReference, ()) {
  const auto [a, b] = *gen_pair();
  const double ref = ref_l2_sq(a, b);
  const double got = dist::l2_sq(a, b);
  RC_ASSERT(std::abs(got - ref) <= tolerance * ref);
  RC_ASSERT(static_cast<double>(dist::distance(Metric::l2, a, b)) == got);
}

RC_GTEST_PROP(DistanceProperty, DotMatchesDoubleReference, ()) {
  const auto [a, b] = *gen_pair();
  const double got = dist::dot(a, b);
  RC_ASSERT(std::abs(got - ref_dot(a, b)) <= tolerance * ref_abs_dot(a, b));
  RC_ASSERT(static_cast<double>(dist::distance(Metric::inner_product, a, b)) == -got);
}

RC_GTEST_PROP(DistanceProperty, CosineMatchesDoubleReference, ()) {
  auto [a, b] = *gen_pair();
  const double na = ref_norm(a);
  const double nb = ref_norm(b);
  // Cosine similarity of a zero vector is defined as 0 (normalize leaves it at zero).
  const double ref = 1.0 - ((na == 0.0 || nb == 0.0) ? 0.0 : ref_dot(a, b) / (na * nb));

  dist::normalize(a);
  dist::normalize(b);
  const double got = dist::distance(Metric::cosine, a, b);
  // Σ|âᵢb̂ᵢ| <= 1 for unit vectors; the bound also absorbs normalisation rounding (~2 ulp).
  RC_ASSERT(std::abs(got - ref) <= tolerance * ref_abs_dot(a, b));
}

RC_GTEST_PROP(DistanceProperty, NormalizeGivesUnitNorm, ()) {
  auto [a, unused] = *gen_pair();
  const bool zero = ref_norm(a) == 0.0;
  dist::normalize(a);
  if (zero) {
    for (const float x : a) {
      RC_ASSERT(x == 0.0F);
    }
  } else {
    RC_ASSERT(std::abs(ref_norm(a) - 1.0) <= 1e-6);
  }
}

// ---- deterministic unit tests ---------------------------------------------------------------

TEST(Distance, KnownValues) {
  const std::vector<float> a{1.0F, 2.0F, 3.0F};
  const std::vector<float> b{4.0F, 6.0F, 3.0F};
  EXPECT_EQ(dist::l2_sq(a, b), 25.0F);
  EXPECT_EQ(dist::dot(a, b), 25.0F);
  EXPECT_EQ(dist::distance(Metric::inner_product, a, b), -25.0F);
}

TEST(Distance, EveryRemainderLengthIsExact) {
  // Integer-valued inputs make every sum exact, so any lane/remainder bug shows as a mismatch.
  for (std::size_t n = 1; n <= 33; ++n) {
    std::vector<float> a(n);
    std::vector<float> b(n);
    for (std::size_t i = 0; i < n; ++i) {
      a[i] = static_cast<float>(i + 1);
      b[i] = static_cast<float>(2 * i);
    }
    EXPECT_EQ(static_cast<double>(dist::l2_sq(a, b)), ref_l2_sq(a, b)) << "n=" << n;
    EXPECT_EQ(static_cast<double>(dist::dot(a, b)), ref_dot(a, b)) << "n=" << n;
  }
}

TEST(Distance, EmptyVectorsGiveZero) {
  const std::vector<float> e;
  EXPECT_EQ(dist::l2_sq(e, e), 0.0F);
  EXPECT_EQ(dist::dot(e, e), 0.0F);
}

TEST(Distance, CosineOfParallelAndOrthogonal) {
  std::vector<float> a{3.0F, 0.0F};
  std::vector<float> b{5.0F, 0.0F};
  std::vector<float> c{0.0F, 2.0F};
  dist::normalize(a);
  dist::normalize(b);
  dist::normalize(c);
  EXPECT_FLOAT_EQ(dist::distance(Metric::cosine, a, b), 0.0F);
  EXPECT_FLOAT_EQ(dist::distance(Metric::cosine, a, c), 1.0F);
}

TEST(Distance, NormalizeZeroVectorStaysZero) {
  std::vector<float> z(5, 0.0F);
  dist::normalize(z);
  for (const float x : z) {
    EXPECT_EQ(x, 0.0F);
  }
}

TEST(Metric, ParseAndPrintRoundTrip) {
  for (const Metric m : {Metric::l2, Metric::inner_product, Metric::cosine}) {
    EXPECT_EQ(vindex::parse_metric(vindex::to_string(m)), m);
  }
  EXPECT_EQ(vindex::parse_metric("angular"), Metric::cosine);
  EXPECT_EQ(vindex::parse_metric("euclidean"), Metric::l2);
  EXPECT_EQ(vindex::parse_metric("inner_product"), Metric::inner_product);
}

TEST(Metric, ParseRejectsUnknown) {
  EXPECT_THROW((void)vindex::parse_metric("manhattan"), vindex::InvalidArgument);
  EXPECT_THROW((void)vindex::parse_metric(""), vindex::InvalidArgument);
}

}  // namespace
