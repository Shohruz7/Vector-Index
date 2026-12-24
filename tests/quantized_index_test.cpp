// Index::quantize() and search on a quantized index (ADR 0004).
#include <gtest/gtest.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <limits>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "distance/distance.hpp"
#include "quant/scalar_quantizer.hpp"
#include "vindex/brute_force.hpp"
#include "vindex/error.hpp"
#include "vindex/index.hpp"

namespace {

namespace fs = std::filesystem;
using vindex::Index;
using vindex::IndexParams;
using vindex::InvalidArgument;
using vindex::IoError;
using vindex::Matrix;
using vindex::Metric;
using vindex::Neighbor;

/// A directory of its own for every test, removed afterwards.
class TempDir {
 public:
  TempDir() {
    std::string name = testing::UnitTest::GetInstance()->current_test_info()->name();
    std::ranges::replace(name, '/', '-');
    path_ = fs::temp_directory_path() / std::format("vindex-quant-{}-{}", ::getpid(), name);
    fs::create_directories(path_);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  TempDir(TempDir&&) = delete;
  TempDir& operator=(TempDir&&) = delete;
  ~TempDir() {
    std::error_code ignored;
    fs::remove_all(path_, ignored);
  }
  [[nodiscard]] fs::path file(const char* name = "f32.tmp") const { return path_ / name; }

 private:
  fs::path path_;
};

/// Small integers, so that equal distances are common.
Matrix<float> random_matrix(std::size_t rows, std::size_t dims, unsigned seed, int spread = 3) {
  std::mt19937 rng(seed);  // NOLINT(cert-msc32-c,cert-msc51-cpp): fixed seed on purpose
  std::uniform_int_distribution<int> value(-spread, spread);
  Matrix<float> m(rows, dims);
  for (std::size_t i = 0; i < rows; ++i) {
    for (float& x : m.row(i)) {
      x = static_cast<float>(value(rng));
    }
  }
  return m;
}

bool same(const std::vector<Neighbor>& a, const std::vector<Neighbor>& b) {
  bool equal = a.size() == b.size();
  for (std::size_t i = 0; equal && i < a.size(); ++i) {
    equal = a[i].label == b[i].label && a[i].distance == b[i].distance;
  }
  return equal;
}

constexpr std::size_t n = 300;
constexpr std::size_t dims = 12;

Index built(Metric metric, const Matrix<float>& base) {
  Index index(IndexParams{.dims = base.dims(), .metric = metric, .capacity = base.rows() + 5});
  index.add_batch(base);
  return index;
}

class QuantizedIndex : public testing::TestWithParam<Metric> {};

TEST_P(QuantizedIndex, SearchWithoutRerankEqualsBruteForceOverTheCodes) {
  const TempDir tmp;
  const Metric metric = GetParam();
  const Matrix<float> base = random_matrix(n, dims, 1);
  const Matrix<float> queries = random_matrix(20, dims, 2);
  Index index = built(metric, base);
  index.quantize(tmp.file());
  EXPECT_TRUE(index.quantized());
  EXPECT_FALSE(fs::exists(tmp.file()));

  // The same codes, computed here (rows and queries normalised for cosine, as the index does).
  const auto normalised = [metric](const Matrix<float>& m) {
    Matrix<float> out = m.clone();
    for (std::size_t i = 0; metric == Metric::cosine && i < out.rows(); ++i) {
      vindex::distance::normalize(out.row(i));
    }
    return out;
  };
  const Matrix<float> rows = normalised(base);
  const Matrix<float> qs = normalised(queries);
  const auto quantizer = vindex::quant::ScalarQuantizer::train(metric, rows, n);
  std::vector<std::int8_t> query(dims);
  std::vector<std::int8_t> row(dims);
  for (std::size_t q = 0; q < queries.rows(); ++q) {
    quantizer.encode(qs.row(q), query);
    std::vector<std::pair<float, std::uint32_t>> expected;
    expected.reserve(n);
    for (std::uint32_t i = 0; i < n; ++i) {
      quantizer.encode(rows.row(i), row);
      expected.emplace_back(vindex::distance::distance(metric, query, row), i);
    }
    std::ranges::sort(expected);
    const auto got = index.search(queries.row(q), 10, n);
    ASSERT_EQ(got.size(), 10U);
    for (std::size_t c = 0; c < got.size(); ++c) {
      EXPECT_EQ(got[c].label, expected[c].second) << "q " << q << " c " << c;
      EXPECT_EQ(got[c].distance, quantizer.to_metric(expected[c].first));
    }
    EXPECT_TRUE(same(index.search(queries.row(q), 10, n, 0), got));
  }
}

// Re-ranking everything is exact search, bit for bit.
TEST_P(QuantizedIndex, FullRerankEqualsTheF32ExhaustiveSearch) {
  const TempDir tmp;
  const Metric metric = GetParam();
  const Matrix<float> base = random_matrix(n, dims, 3);
  const Matrix<float> queries = random_matrix(20, dims, 4);
  Index index = built(metric, base);
  const vindex::SearchResult f32 = index.search(queries, 10, n);
  index.quantize(tmp.file());
  const vindex::SearchResult got = index.search(queries, 10, n, n);
  EXPECT_TRUE(std::ranges::equal(got.labels.data(), f32.labels.data()));
  EXPECT_TRUE(std::ranges::equal(got.distances.data(), f32.distances.data()));
  const auto truth = vindex::brute_force_knn(base, queries, 10, metric);
  for (std::size_t q = 0; q < queries.rows(); ++q) {
    for (std::size_t c = 0; c < 10; ++c) {
      EXPECT_NEAR(got.distances.row(q)[c], truth.distances.row(q)[c], 1e-5F);
    }
  }
}

// A partial re-rank is exactly: take the best R by codes, order those by their f32 distance, cut to
// k. Real-valued data, so codes and f32 disagree about the order.
TEST_P(QuantizedIndex, PartialRerankReordersTheBestCodeCandidates) {
  const TempDir tmp;
  const Metric metric = GetParam();
  constexpr std::size_t k = 5;
  constexpr std::size_t depth = 30;
  constexpr std::size_t ef = 60;
  std::mt19937 rng(12);  // NOLINT(cert-msc32-c,cert-msc51-cpp): fixed seed on purpose
  std::normal_distribution<float> gauss(0.0F, 1.0F);
  const auto sample = [&](std::size_t count) {
    Matrix<float> m(count, dims);
    for (std::size_t i = 0; i < count; ++i) {
      for (float& x : m.row(i)) {
        x = gauss(rng);
      }
      if (metric == Metric::cosine) {
        vindex::distance::normalize(m.row(i));
      }
    }
    return m;
  };
  const Matrix<float> base = sample(n);
  const Matrix<float> queries = sample(20);
  Index index = built(metric, base);
  index.quantize(tmp.file());
  // What the index stores and compares against: for cosine it normalises rows and query again.
  const auto stored = [metric](std::span<const float> v) {
    std::vector<float> out(v.begin(), v.end());
    if (metric == Metric::cosine) {
      vindex::distance::normalize(out);
    }
    return out;
  };
  for (std::size_t q = 0; q < queries.rows(); ++q) {
    const std::vector<float> query = stored(queries.row(q));
    std::vector<std::pair<float, std::uint64_t>> expected;
    for (const Neighbor& c : index.search(queries.row(q), depth, ef, 0)) {
      expected.emplace_back(vindex::distance::distance(metric, query, stored(base.row(c.label))),
                            c.label);
    }
    ASSERT_EQ(expected.size(), depth);
    std::ranges::sort(expected);
    const auto got = index.search(queries.row(q), k, ef, depth);
    ASSERT_EQ(got.size(), k);
    for (std::size_t c = 0; c < k; ++c) {
      EXPECT_EQ(got[c].label, expected[c].second) << "q " << q << " c " << c;
      EXPECT_EQ(got[c].distance, expected[c].first);
    }
  }
}

INSTANTIATE_TEST_SUITE_P(AllMetrics, QuantizedIndex,
                         testing::Values(Metric::l2, Metric::inner_product, Metric::cosine),
                         [](const auto& test) {
                           return std::string(vindex::to_string(test.param));
                         });

TEST(Quantize, ReportsMemoryByComponent) {
  const TempDir tmp;
  constexpr std::size_t wide = 100;  // 400 B pads to 448, 100 codes pad to 128
  const Matrix<float> base = random_matrix(50, wide, 5);
  Index index = built(Metric::l2, base);
  const vindex::IndexMemory before = index.memory();
  EXPECT_EQ(before.f32_heap_bytes, 55U * 448);  // capacity rows
  EXPECT_EQ(before.f32_file_bytes, 0U);
  EXPECT_EQ(before.code_bytes, 0U);
  EXPECT_GT(before.link_bytes, 0U);
  index.quantize(tmp.file());
  const vindex::IndexMemory after = index.memory();
  EXPECT_EQ(after.f32_heap_bytes, 0U);
  EXPECT_EQ(after.f32_file_bytes, 50U * 448);  // stored rows only
  EXPECT_EQ(after.code_bytes, 50U * 128);
  EXPECT_EQ(after.link_bytes, before.link_bytes);
}

TEST(Quantize, KeepsSizeStatsLabelsPaddingAndMoves) {
  const TempDir tmp;
  Index index(IndexParams{.dims = 2, .capacity = 8});
  index.add(std::vector<float>{0, 0}, 70);
  index.add(std::vector<float>{5, 5}, 71);
  index.quantize(tmp.file());
  EXPECT_EQ(index.size(), 2U);
  EXPECT_EQ(index.stats().size, 2U);
  const Index moved = std::move(index);
  EXPECT_TRUE(moved.quantized());
  const Matrix<float> query(1, 2);
  const auto r = moved.search(query, 3, 8, 3);
  EXPECT_EQ(r.labels.row(0)[0], 70U);
  EXPECT_EQ(r.labels.row(0)[1], 71U);
  EXPECT_EQ(r.labels.row(0)[2], vindex::no_label);
  EXPECT_EQ(r.distances.row(0)[1], 50.0F);
  EXPECT_EQ(r.distances.row(0)[2], std::numeric_limits<float>::infinity());
}

TEST(Quantize, ReadOnlyAfterwards) {
  const TempDir tmp;
  const Matrix<float> base = random_matrix(20, 4, 6);
  Index index = built(Metric::l2, base);
  index.quantize(tmp.file());
  EXPECT_THROW(index.add(std::vector<float>{1, 2, 3, 4}, 999), InvalidArgument);
  EXPECT_THROW(index.add_batch(base), InvalidArgument);
  EXPECT_NO_THROW(index.add_batch(Matrix<float>()));  // adding nothing stays a no-op
  EXPECT_EQ(index.size(), 20U);
}

TEST(Quantize, RejectsAnEmptyIndexASecondCallAndTooManyDims) {
  const TempDir tmp;
  Index empty(IndexParams{.dims = 4, .capacity = 4});
  EXPECT_THROW(empty.quantize(tmp.file()), InvalidArgument);
  EXPECT_FALSE(fs::exists(tmp.file()));

  Index index = built(Metric::l2, random_matrix(10, 4, 7));
  index.quantize(tmp.file());
  EXPECT_THROW(index.quantize(tmp.file("second")), InvalidArgument);
  EXPECT_FALSE(fs::exists(tmp.file("second")));

  Index wide(IndexParams{.dims = 33'287, .capacity = 1});
  wide.add(std::vector<float>(33'287, 1.0F), 0);
  EXPECT_THROW(wide.quantize(tmp.file("wide")), InvalidArgument);
  EXPECT_FALSE(wide.quantized());
  EXPECT_FALSE(fs::exists(tmp.file("wide")));
}

// A failed quantize() leaves the f32 index exactly as it was.
void expect_unchanged(Index& index, const Matrix<float>& queries,
                      const vindex::SearchResult& before) {
  EXPECT_FALSE(index.quantized());
  const vindex::SearchResult now = index.search(queries, 5, 50);
  EXPECT_TRUE(std::ranges::equal(now.labels.data(), before.labels.data()));
  EXPECT_TRUE(std::ranges::equal(now.distances.data(), before.distances.data()));
}

TEST(Quantize, AFailedWriteLeavesTheIndexUsable) {
  const TempDir tmp;
  const Matrix<float> base = random_matrix(500, 16, 8);
  const Matrix<float> queries = random_matrix(5, 16, 9);
  Index index = built(Metric::l2, base);
  const vindex::SearchResult before = index.search(queries, 5, 50);

  EXPECT_THROW(index.quantize(tmp.file("missing") / "f32.tmp"), IoError);
  expect_unchanged(index, queries, before);

  rlimit old{};
  ASSERT_EQ(getrlimit(RLIMIT_FSIZE, &old), 0);
  auto* const old_handler = std::signal(SIGXFSZ, SIG_IGN);
  rlimit small = old;
  small.rlim_cur = 4096;
  ASSERT_EQ(setrlimit(RLIMIT_FSIZE, &small), 0);
  EXPECT_THROW(index.quantize(tmp.file()), IoError);
  ASSERT_EQ(setrlimit(RLIMIT_FSIZE, &old), 0);
  (void)std::signal(SIGXFSZ, old_handler);
  EXPECT_FALSE(fs::exists(tmp.file()));
  expect_unchanged(index, queries, before);

  index.add(base.row(0), 10'000);  // still writable
  index.quantize(tmp.file());      // and a retry works
  EXPECT_TRUE(index.quantized());
}

TEST(Rerank, ValidatesTheDepthOnEveryForm) {
  const TempDir tmp;
  const Matrix<float> base = random_matrix(30, 4, 10);
  Index index = built(Metric::l2, base);
  const std::vector<float> q{0, 0, 0, 0};
  const Matrix<float> none;
  EXPECT_THROW((void)index.search(q, 5, 10, 10), InvalidArgument);  // f32 index
  EXPECT_THROW((void)index.search(none, 5, 10, 10), InvalidArgument);
  EXPECT_THROW((void)index.search_with_stats(q, 5, 10, 10), InvalidArgument);
  EXPECT_TRUE(same(index.search(q, 5, 10, 0), index.search(q, 5, 10)));

  index.quantize(tmp.file());
  for (const std::size_t bad : {1U, 4U}) {
    EXPECT_THROW((void)index.search(q, 5, 10, bad), InvalidArgument);
    EXPECT_THROW((void)index.search(none, 5, 10, bad), InvalidArgument);
    EXPECT_THROW((void)index.search_with_stats(q, 5, 10, bad), InvalidArgument);
  }
  EXPECT_THROW((void)index.search(q, 0, 10, 0), InvalidArgument);
  EXPECT_EQ(index.search(q, 5, 10, 5).size(), 5U);
  EXPECT_EQ(index.search(q, 5, 10, 1000).size(), 5U);
}

TEST(Rerank, CountsItsDistancesApart) {
  const TempDir tmp;
  Index index = built(Metric::l2, random_matrix(100, 8, 11));
  index.quantize(tmp.file());
  const std::vector<float> q(8, 0.5F);
  const auto plain = index.search_with_stats(q, 5, 40, 0);
  EXPECT_EQ(plain.stats.rerank_distances, 0U);
  const auto reranked = index.search_with_stats(q, 5, 40, 20);
  EXPECT_EQ(reranked.stats.rerank_distances, 20U);
  EXPECT_EQ(reranked.stats.distance_computations, plain.stats.distance_computations);
  EXPECT_TRUE(same(reranked.neighbors, index.search(q, 5, 40, 20)));
  EXPECT_EQ(index.search_with_stats(q, 5, 10, 1000).stats.rerank_distances, 100U);
}

}  // namespace
