// The int8 scalar quantizer (ADR 0004).
#include <gtest/gtest.h>
// rapidcheck/gtest.h requires gtest.h first.
#include <rapidcheck/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <vector>

#include "distance/distance.hpp"
#include "distance/kernels.hpp"
#include "quant/scalar_quantizer.hpp"
#include "vindex/error.hpp"

namespace {

using vindex::Matrix;
using vindex::Metric;
using vindex::quant::ScalarQuantizer;
using Codes = std::vector<std::int8_t>;

Matrix<float> matrix(std::initializer_list<std::vector<float>> rows) {
  Matrix<float> m(rows.size(), rows.begin()->size());
  std::size_t i = 0;
  for (const auto& row : rows) {
    std::ranges::copy(row, m.row(i++).begin());
  }
  return m;
}

Codes encode(const ScalarQuantizer& q, const std::vector<float>& v) {
  Codes out(v.size());
  q.encode(v, out);
  return out;
}

TEST(ScalarQuantizer, L2MapsMinAndMaxToTheEnds) {
  const auto q = ScalarQuantizer::train(Metric::l2, matrix({{0.0F, 254.0F}, {127.0F, 1.0F}}), 2);
  EXPECT_EQ(q.scale(), 1.0F);
  EXPECT_EQ(q.offset(), 127.0);
  EXPECT_EQ(encode(q, {0.0F, 254.0F}), (Codes{-127, 127}));
  EXPECT_EQ(encode(q, {127.0F, 130.0F}), (Codes{0, 3}));
  EXPECT_EQ(q.to_metric(9.0F), 9.0F);
}

TEST(ScalarQuantizer, InnerProductAndCosineScaleByTheLargestMagnitude) {
  const auto rows = matrix({{-254.0F, 100.0F}});
  const auto ip = ScalarQuantizer::train(Metric::inner_product, rows, 1);
  EXPECT_EQ(ip.scale(), 2.0F);
  EXPECT_EQ(ip.offset(), 0.0);
  EXPECT_EQ(encode(ip, {-254.0F, 100.0F}), (Codes{-127, 50}));
  EXPECT_EQ(ip.to_metric(-10.0F), -40.0F);  // code distance is -dot

  const auto cos = ScalarQuantizer::train(Metric::cosine, matrix({{1.0F, 0.0F}}), 1);
  // 1 - dot of a unit vector with itself is 0.
  EXPECT_NEAR(cos.to_metric(-127.0F * 127.0F), 0.0F, 1e-6F);
}

TEST(ScalarQuantizer, ConstantAndZeroDataUseScaleOne) {
  const auto constant = ScalarQuantizer::train(Metric::l2, matrix({{5.0F, 5.0F}}), 1);
  EXPECT_EQ(constant.scale(), 1.0F);
  EXPECT_EQ(encode(constant, {5.0F, 8.0F}), (Codes{0, 3}));
  for (const Metric m : {Metric::inner_product, Metric::cosine}) {
    const auto zero = ScalarQuantizer::train(m, matrix({{0.0F, 0.0F}}), 1);
    EXPECT_EQ(zero.scale(), 1.0F);
    EXPECT_EQ(encode(zero, {0.0F, 0.0F}), (Codes{0, 0}));
  }
}

TEST(ScalarQuantizer, AllNegativeData) {
  const auto q = ScalarQuantizer::train(Metric::l2, matrix({{-300.0F, -46.0F}}), 1);
  EXPECT_EQ(encode(q, {-300.0F, -46.0F}), (Codes{-127, 127}));
}

TEST(ScalarQuantizer, LargeValuesInANarrowRangeKeepBothEnds) {
  // Floats near 1e7 are 1 apart, so the midpoint of this range is not a float.
  const auto q = ScalarQuantizer::train(Metric::l2, matrix({{1e7F, 1e7F + 1.0F}}), 1);
  EXPECT_EQ(encode(q, {1e7F, 1e7F + 1.0F}), (Codes{-127, 127}));
}

TEST(ScalarQuantizer, TrainsOnTheFirstCountRowsOnly) {
  const auto rows = matrix({{0.0F, 254.0F}, {-1e6F, 1e6F}});
  EXPECT_EQ(ScalarQuantizer::train(Metric::l2, rows, 1).scale(), 1.0F);
}

TEST(ScalarQuantizer, OutOfRangeValuesClamp) {
  const auto q = ScalarQuantizer::train(Metric::l2, matrix({{0.0F, 254.0F}}), 1);
  const float huge = std::numeric_limits<float>::max();
  EXPECT_EQ(encode(q, {-huge, huge}), (Codes{-127, 127}));
  EXPECT_EQ(encode(q, {-1.0F, 255.0F}), (Codes{-127, 127}));
}

TEST(ScalarQuantizer, RangeWiderThanFloatMaxStaysFinite) {
  const float huge = std::numeric_limits<float>::max();
  const auto q = ScalarQuantizer::train(Metric::l2, matrix({{-huge, huge}}), 1);
  EXPECT_TRUE(std::isfinite(q.scale()));
  EXPECT_EQ(encode(q, {-huge, huge}), (Codes{-127, 127}));
}

TEST(ScalarQuantizer, RejectsBadTrainingInput) {
  const auto rows = matrix({{1.0F, 2.0F}});
  EXPECT_THROW((void)ScalarQuantizer::train(Metric::l2, rows, 0), vindex::InvalidArgument);
  EXPECT_THROW((void)ScalarQuantizer::train(Metric::l2, rows, 2), vindex::InvalidArgument);
  const Matrix<float> wide(1, vindex::distance::max_i8_dims + 1);
  EXPECT_THROW((void)ScalarQuantizer::train(Metric::l2, wide, 1), vindex::InvalidArgument);
  const Matrix<float> widest(1, vindex::distance::max_i8_dims);
  EXPECT_NO_THROW((void)ScalarQuantizer::train(Metric::l2, widest, 1));
}

RC_GTEST_PROP(ScalarQuantizerProperty, RoundTripErrorIsAtMostHalfAStep, ()) {
  const auto metric = *rc::gen::element(Metric::l2, Metric::inner_product, Metric::cosine);
  const auto dims = *rc::gen::inRange<std::size_t>(1, 65);
  const auto values =
      *rc::gen::container<std::vector<int>>(3 * dims, rc::gen::inRange(-1'000'000, 1'000'001));
  Matrix<float> rows(3, dims);
  for (std::size_t i = 0; i < 3; ++i) {
    for (std::size_t j = 0; j < dims; ++j) {
      rows.row(i)[j] = static_cast<float>(values[(i * dims) + j]) / 1000.0F;
    }
  }
  const auto q = ScalarQuantizer::train(metric, rows, 3);
  Codes codes(dims);
  for (std::size_t i = 0; i < 3; ++i) {
    q.encode(rows.row(i), codes);
    for (std::size_t j = 0; j < dims; ++j) {
      const double decoded =
          (static_cast<double>(codes[j]) * static_cast<double>(q.scale())) + q.offset();
      const double error = std::abs(decoded - static_cast<double>(rows.row(i)[j]));
      RC_ASSERT(error <= (static_cast<double>(q.scale()) / 2) + 1e-3);
    }
  }
}

TEST(ScalarQuantizer, SkippedRowsDontAffectTheScale) {
  const Matrix<float> rows = matrix({{0.0F, 254.0F}, {1e6F, -1e6F}});
  const auto q = ScalarQuantizer::train(Metric::l2, rows, 2, [](std::size_t i) { return i == 1; });
  EXPECT_EQ(q.scale(), 1.0F);
  EXPECT_EQ(q.offset(), 127.0);
  const auto none = ScalarQuantizer::train(Metric::l2, rows, 2, [](std::size_t) { return true; });
  EXPECT_EQ(none.scale(), 1.0F);
  EXPECT_EQ(none.offset(), 0.0);
}

}  // namespace
