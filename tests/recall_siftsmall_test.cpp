// Brute force vs. the provided siftsmall ground truth must give recall@10 == 1.0 (M1 acceptance).
//
// Data: $VINDEX_DATA_DIR, else <repo>/data (fetched by `make data` or
// `scripts/fetch_data.sh siftsmall`). Missing data skips the test, unless VINDEX_REQUIRE_DATA=1
// (set in CI), in which case it fails.
#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <string_view>

#include "vindex/brute_force.hpp"
#include "vindex/data.hpp"
#include "vindex/recall.hpp"

namespace {

namespace fs = std::filesystem;

fs::path data_dir() {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): read once, before any threads start
  const char* env = std::getenv("VINDEX_DATA_DIR");
  return env != nullptr ? fs::path(env) : fs::path(VINDEX_SOURCE_DIR) / "data";
}

bool data_required() {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): read once, before any threads start
  const char* env = std::getenv("VINDEX_REQUIRE_DATA");
  return env != nullptr && std::string_view(env) == "1";
}

TEST(RecallSiftsmall, BruteForceRecallAt10IsExactlyOne) {
  const fs::path dir = data_dir() / "siftsmall";
  if (!fs::exists(dir / "siftsmall_base.fvecs")) {
    if (data_required()) {
      FAIL() << "siftsmall not found in " << dir << " and VINDEX_REQUIRE_DATA=1";
    }
    GTEST_SKIP() << "siftsmall not found in " << dir << " (run `make data`)";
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
