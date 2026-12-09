#include "vindex/recall.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "vindex/error.hpp"

namespace {

using vindex::InvalidArgument;
using vindex::Matrix;

Matrix<std::uint32_t> ids(const std::vector<std::vector<std::uint32_t>>& rows) {
  Matrix<std::uint32_t> m(rows.size(), rows.front().size());
  for (std::size_t i = 0; i < rows.size(); ++i) {
    for (std::size_t j = 0; j < rows[i].size(); ++j) {
      m.row(i)[j] = rows[i][j];
    }
  }
  return m;
}

TEST(Recall, Perfect) {
  const auto gt = ids({{1, 2, 3}, {4, 5, 6}});
  EXPECT_DOUBLE_EQ(vindex::recall_at_k(ids({{3, 2, 1}, {4, 5, 6}}), gt, 3), 1.0);
}

TEST(Recall, PartialAndZeroOverlap) {
  const auto gt = ids({{1, 2, 3, 4}, {5, 6, 7, 8}});
  const auto res = ids({{1, 9, 3, 10}, {11, 12, 13, 14}});
  EXPECT_DOUBLE_EQ(vindex::recall_at_k(res, gt, 4), (0.5 + 0.0) / 2);
}

TEST(Recall, OnlyFirstKOfEachSideCounts) {
  // Ground truth is wider than k (like SIFT's 100-wide GT with k = 10).
  const auto gt = ids({{1, 2, 3, 4, 5, 6}});
  const auto res = ids({{2, 1, 6, 5}});
  EXPECT_DOUBLE_EQ(vindex::recall_at_k(res, gt, 2), 1.0);
  EXPECT_DOUBLE_EQ(vindex::recall_at_k(res, gt, 4), 0.5);  // 6 and 5 are outside gt's top 4
}

TEST(Recall, DuplicateResultIdsCountOnce) {
  EXPECT_DOUBLE_EQ(vindex::recall_at_k(ids({{1, 1, 1}}), ids({{1, 2, 3}}), 3), 1.0 / 3.0);
}

TEST(Recall, KZeroThrows) {
  EXPECT_THROW((void)vindex::recall_at_k(ids({{1}}), ids({{1}}), 0), InvalidArgument);
}

TEST(Recall, KLargerThanEitherWidthThrows) {
  EXPECT_THROW((void)vindex::recall_at_k(ids({{1, 2}}), ids({{1, 2, 3}}), 3), InvalidArgument);
  EXPECT_THROW((void)vindex::recall_at_k(ids({{1, 2, 3}}), ids({{1, 2}}), 3), InvalidArgument);
}

TEST(Recall, EmptyGroundTruthThrows) {
  EXPECT_THROW(
      (void)vindex::recall_at_k(Matrix<std::uint32_t>(0, 10), Matrix<std::uint32_t>(0, 10), 10),
      InvalidArgument);
  EXPECT_THROW((void)vindex::recall_at_k(Matrix<std::uint32_t>(), Matrix<std::uint32_t>(), 1),
               InvalidArgument);
}

TEST(Recall, RowCountMismatchThrows) {
  EXPECT_THROW((void)vindex::recall_at_k(ids({{1}}), ids({{1}, {2}}), 1), InvalidArgument);
}

}  // namespace
