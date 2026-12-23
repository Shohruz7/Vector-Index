// Concurrent use of one Index (ADR 0003). Most of the value is in `make test-tsan`.

#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <latch>
#include <random>
#include <thread>
#include <vector>

#include "scratch_pool.hpp"
#include "vindex/index.hpp"
#include "vindex/matrix.hpp"
#include "vindex/metric.hpp"

namespace {

using vindex::Index;
using vindex::Matrix;
using vindex::Metric;
using vindex::Neighbor;
using vindex::ScratchPool;

Matrix<float> random_matrix(std::size_t rows, std::size_t dims, std::uint32_t seed) {
  std::mt19937 rng(seed);
  std::normal_distribution<float> normal;
  Matrix<float> m(rows, dims);
  for (std::size_t i = 0; i < rows; ++i) {
    for (float& x : m.row(i)) {
      x = normal(rng);
    }
  }
  return m;
}

bool same(const std::vector<Neighbor>& a, const std::vector<Neighbor>& b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (a[i].label != b[i].label || a[i].distance != b[i].distance) {
      return false;
    }
  }
  return true;
}

TEST(ScratchPool, ReusesReturnedObjectsAndNeverSharesOne) {
  const ScratchPool<std::vector<float>> pool(3);
  const std::vector<float>* first = nullptr;
  {
    const auto a = pool.borrow();
    const auto b = pool.borrow();
    EXPECT_EQ(a->size(), 3U);
    EXPECT_NE(a.get(), b.get());
    first = a.get();  // destroyed last, so it is the next one handed out
  }
  const auto c = pool.borrow();
  EXPECT_EQ(c.get(), first);
}

class ConcurrentSearch : public ::testing::TestWithParam<Metric> {};

TEST_P(ConcurrentSearch, EveryThreadGetsTheSingleThreadResults) {
  constexpr std::size_t k = 10;
  constexpr std::size_t ef = 40;
  constexpr std::size_t threads = 8;
  const Matrix<float> base = random_matrix(1000, 16, 1);
  const Matrix<float> queries = random_matrix(50, 16, 2);
  Index index({.dims = 16, .metric = GetParam(), .capacity = 1000});
  index.add_batch(base);

  std::vector<std::vector<Neighbor>> expected;
  expected.reserve(queries.rows());
  for (std::size_t q = 0; q < queries.rows(); ++q) {
    expected.push_back(index.search(queries.row(q), k, ef));
  }

  std::atomic<std::size_t> wrong = 0;
  std::latch start(threads);
  {
    std::vector<std::jthread> pool;
    pool.reserve(threads);
    for (std::size_t t = 0; t < threads; ++t) {
      pool.emplace_back([&, t] {
        start.arrive_and_wait();
        for (std::size_t i = 0; i < 4 * queries.rows(); ++i) {
          const std::size_t q = (i + (t * 7)) % queries.rows();  // threads run different queries
          const bool ok =
              i % 2 == 0
                  ? same(index.search(queries.row(q), k, ef), expected[q])
                  : same(index.search_with_stats(queries.row(q), k, ef).neighbors, expected[q]);
          wrong += ok ? 0 : 1;
        }
      });
    }
  }
  EXPECT_EQ(wrong, 0U);
}

INSTANTIATE_TEST_SUITE_P(AllMetrics, ConcurrentSearch,
                         ::testing::Values(Metric::l2, Metric::inner_product, Metric::cosine));

}  // namespace
