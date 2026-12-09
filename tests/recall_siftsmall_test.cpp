// Brute force vs. the provided siftsmall ground truth must give recall@10 == 1.0 (M1 acceptance).
//
// Data location and skip rules: tests/test_data.hpp.
#include <gtest/gtest.h>

#include <filesystem>

#include "test_data.hpp"
#include "vindex/brute_force.hpp"
#include "vindex/data.hpp"
#include "vindex/recall.hpp"

namespace {

namespace fs = std::filesystem;

TEST(RecallSiftsmall, BruteForceRecallAt10IsExactlyOne) {
  const fs::path dir = vindex::test::data_dir() / "siftsmall";
  if (const auto why = vindex::test::missing_data(dir / "siftsmall_base.fvecs")) {
    GTEST_SKIP() << *why;
  }
  const auto base = vindex::load_fvecs(dir / "siftsmall_base.fvecs", 128);
  const auto queries = vindex::load_fvecs(dir / "siftsmall_query.fvecs", 128);
  const auto gt = vindex::load_ivecs(dir / "siftsmall_groundtruth.ivecs");
  ASSERT_EQ(base.rows(), 10'000U);
  ASSERT_EQ(queries.rows(), 100U);
  ASSERT_EQ(gt.rows(), 100U);

  const auto result = vindex::brute_force_knn(base, queries, 10, vindex::Metric::l2, 4);
  EXPECT_EQ(vindex::recall_at_k(result.ids, gt, 10), 1.0);
}

}  // namespace
