#include "vindex/brute_force.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <random>
#include <vector>

#include "vindex/error.hpp"
#include "vindex/matrix.hpp"

namespace {

using vindex::InvalidArgument;
using vindex::Matrix;
using vindex::Metric;

Matrix<float> make(const std::vector<std::vector<float>>& rows) {
  Matrix<float> m(rows.size(), rows.front().size());
  for (std::size_t i = 0; i < rows.size(); ++i) {
    for (std::size_t j = 0; j < rows[i].size(); ++j) {
      m.row(i)[j] = rows[i][j];
    }
  }
  return m;
}

std::vector<std::uint32_t> ids_of(const vindex::KnnResult& r, std::size_t q) {
  const auto row = r.ids.row(q);
  return {row.begin(), row.end()};
}

// 2-D points: 0 (0,0)  1 (1,0)  2 (0,2)  3 (3,3)  4 (-1,-1)
Matrix<float> points() { return make({{0, 0}, {1, 0}, {0, 2}, {3, 3}, {-1, -1}}); }

TEST(BruteForce, L2HandMadePoints) {
  const auto r =
      vindex::brute_force_knn(points(), make({{0.9F, 0.1F}, {2.5F, 2.0F}}), 3, Metric::l2);
  EXPECT_EQ(ids_of(r, 0), (std::vector<std::uint32_t>{1, 0, 2}));
  // Points 1 and 2 are both at 6.25 from (2.5, 2): the tie goes to the smaller id.
  EXPECT_EQ(ids_of(r, 1), (std::vector<std::uint32_t>{3, 1, 2}));
  EXPECT_FLOAT_EQ(r.distances.row(0)[0], 0.02F);
  EXPECT_FLOAT_EQ(r.distances.row(1)[0], 1.25F);
}

TEST(BruteForce, InnerProductPrefersLargestDot) {
  // q = (1, 1): dots are 0, 1, 2, 6, -2  -> distances 0, -1, -2, -6, 2.
  const auto r = vindex::brute_force_knn(points(), make({{1, 1}}), 5, Metric::inner_product);
  EXPECT_EQ(ids_of(r, 0), (std::vector<std::uint32_t>{3, 2, 1, 0, 4}));
  EXPECT_FLOAT_EQ(r.distances.row(0)[0], -6.0F);
  EXPECT_FLOAT_EQ(r.distances.row(0)[4], 2.0F);
}

TEST(BruteForce, CosineIgnoresMagnitude) {
  const auto base = make({{10, 0}, {0, 1}, {1, 1}, {-3, 0}});
  const auto r = vindex::brute_force_knn(base, make({{0.1F, 0}}), 4, Metric::cosine);
  EXPECT_EQ(ids_of(r, 0), (std::vector<std::uint32_t>{0, 2, 1, 3}));
  EXPECT_NEAR(r.distances.row(0)[0], 0.0F, 1e-6F);
  EXPECT_NEAR(r.distances.row(0)[3], 2.0F, 1e-6F);
  // Inputs are not modified.
  EXPECT_EQ(base.row(0)[0], 10.0F);
}

TEST(BruteForce, TiesBrokenBySmallerId) {
  const auto base = make({{1, 0}, {0, 1}, {-1, 0}, {0, -1}, {0, 0}});
  const auto r = vindex::brute_force_knn(base, make({{0, 0}}), 3, Metric::l2);
  EXPECT_EQ(ids_of(r, 0), (std::vector<std::uint32_t>{4, 0, 1}));
}

TEST(BruteForce, NanDistancesRankLast) {
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const auto base = make({{nan, 0}, {5, 5}, {1, 1}});
  const auto r = vindex::brute_force_knn(base, make({{0, 0}}), 3, Metric::l2);
  EXPECT_EQ(ids_of(r, 0), (std::vector<std::uint32_t>{2, 1, 0}));
}

TEST(BruteForce, KEqualsNReturnsEverything) {
  const auto r = vindex::brute_force_knn(points(), make({{0, 0}}), 5, Metric::l2);
  EXPECT_EQ(ids_of(r, 0), (std::vector<std::uint32_t>{0, 1, 4, 2, 3}));
}

TEST(BruteForce, NoQueriesGivesEmptyResult) {
  const auto r = vindex::brute_force_knn(points(), Matrix<float>(0, 2), 2, Metric::l2, 4);
  EXPECT_EQ(r.ids.rows(), 0U);
  EXPECT_EQ(r.ids.dims(), 2U);
}

TEST(BruteForce, RejectsBadArguments) {
  const auto base = points();
  const auto q = make({{0, 0}});
  EXPECT_THROW((void)vindex::brute_force_knn(base, q, 1, Metric::l2, 0), InvalidArgument);
  EXPECT_THROW((void)vindex::brute_force_knn(base, q, 0, Metric::l2), InvalidArgument);
  EXPECT_THROW((void)vindex::brute_force_knn(base, q, 6, Metric::l2), InvalidArgument);
  EXPECT_THROW((void)vindex::brute_force_knn(base, make({{0, 0, 0}}), 1, Metric::l2),
               InvalidArgument);
  EXPECT_THROW((void)vindex::brute_force_knn(Matrix<float>(), q, 1, Metric::l2), InvalidArgument);
}

// Random data with deliberate duplicate vectors (exact distance ties).
Matrix<float> random_matrix(std::size_t rows, std::size_t dims, std::uint32_t seed) {
  std::mt19937 rng(seed);
  std::uniform_int_distribution<int> value(-8, 8);  // small range: many exact ties
  Matrix<float> m(rows, dims);
  for (std::size_t i = 0; i < rows; ++i) {
    for (std::size_t j = 0; j < dims; ++j) {
      m.row(i)[j] = (i % 7 == 3 && i > 0) ? m.row(i - 1)[j] : static_cast<float>(value(rng));
    }
  }
  return m;
}

TEST(BruteForce, MultiThreadedMatchesSingleThreadedExactly) {
  const auto base = random_matrix(500, 12, 1);
  const auto queries = random_matrix(37, 12, 2);
  for (const Metric metric : {Metric::l2, Metric::inner_product, Metric::cosine}) {
    const auto single = vindex::brute_force_knn(base, queries, 10, metric, 1);
    for (const std::size_t threads : {2U, 3U, 7U, 16U, 64U}) {
      const auto multi = vindex::brute_force_knn(base, queries, 10, metric, threads);
      ASSERT_EQ(multi.ids.rows(), single.ids.rows());
      for (std::size_t q = 0; q < queries.rows(); ++q) {
        for (std::size_t i = 0; i < 10; ++i) {
          ASSERT_EQ(multi.ids.row(q)[i], single.ids.row(q)[i])
              << "metric " << vindex::to_string(metric) << " threads " << threads << " q " << q;
          ASSERT_EQ(multi.distances.row(q)[i], single.distances.row(q)[i]);
        }
      }
    }
  }
}

TEST(BruteForce, MatchesNaiveFullSort) {
  const auto base = random_matrix(200, 5, 3);
  const auto queries = random_matrix(10, 5, 4);
  const auto r = vindex::brute_force_knn(base, queries, 7, Metric::l2, 3);
  for (std::size_t q = 0; q < queries.rows(); ++q) {
    std::vector<std::pair<double, std::uint32_t>> all;
    for (std::size_t j = 0; j < base.rows(); ++j) {
      double d = 0;
      for (std::size_t c = 0; c < 5; ++c) {
        const double diff =
            static_cast<double>(queries.row(q)[c]) - static_cast<double>(base.row(j)[c]);
        d += diff * diff;
      }
      all.emplace_back(d, static_cast<std::uint32_t>(j));
    }
    std::ranges::sort(all);
    for (std::size_t i = 0; i < 7; ++i) {
      EXPECT_EQ(r.ids.row(q)[i], all[i].second) << "q " << q << " rank " << i;
    }
  }
}

}  // namespace
