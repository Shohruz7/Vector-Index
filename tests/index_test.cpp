// Public Index API: validation and failure paths, labels, padding, cosine.
#include "vindex/index.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "index_core.hpp"
#include "index_internal.hpp"
#include "vindex/brute_force.hpp"
#include "vindex/error.hpp"

namespace {

using vindex::Index;
using vindex::IndexInternals;
using vindex::IndexParams;
using vindex::IndexStats;
using vindex::InvalidArgument;
using vindex::Matrix;
using vindex::Metric;
using vindex::no_label;
using vindex::SearchWithStats;

IndexParams small(std::size_t dims = 2, std::size_t capacity = 16, Metric metric = Metric::l2) {
  return {.dims = dims, .metric = metric, .m = 4, .ef_construction = 16, .capacity = capacity};
}

// Expects InvalidArgument whose message contains `needle`.
template <class F>
void expect_invalid(const F& f, const std::string& needle) {
  try {
    f();
    ADD_FAILURE() << "expected InvalidArgument mentioning '" << needle << "'";
  } catch (const InvalidArgument& e) {
    EXPECT_NE(std::string(e.what()).find(needle), std::string::npos) << e.what();
  }
}

TEST(Index, RejectsBadParams) {
  auto with = [](auto mutate) {
    IndexParams p = small();
    mutate(p);
    return p;
  };
  expect_invalid([&] { const Index i(with([](IndexParams& p) { p.dims = 0; })); }, "dims");
  expect_invalid([&] { const Index i(with([](IndexParams& p) { p.m = 1; })); }, "IndexParams.m");
  expect_invalid([&] { const Index i(with([](IndexParams& p) { p.m = std::size_t{1} << 40U; })); },
                 "IndexParams.m");
  expect_invalid([&] { const Index i(with([](IndexParams& p) { p.ef_construction = 0; })); },
                 "ef_construction");
  expect_invalid([&] { const Index i(with([](IndexParams& p) { p.capacity = 0; })); }, "capacity");
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange): deliberately out of range
  expect_invalid([&] { const Index i(with([](IndexParams& p) { p.metric = Metric{7}; })); },
                 "metric");
  expect_invalid(
      [&] {
        const Index i(with([](IndexParams& p) {
          // Largest accepted m and capacity: layer 0 would need ~2^65 bytes.
          p.capacity = std::numeric_limits<std::uint32_t>::max() - 1;
          p.m = (std::size_t{1} << 30U) - 1;
        }));
      },
      "overflows");
  expect_invalid(
      [&] {
        const Index i(with([](IndexParams& p) {
          p.capacity = std::numeric_limits<std::uint32_t>::max();  // reserved sentinel id
        }));
      },
      "capacity");
}

TEST(Index, EmptyIndexSearch) {
  const Index idx(small());
  const std::vector<float> q{1, 2};
  EXPECT_TRUE(idx.search(q, 3, 10).empty());
  const Matrix<float> qs(2, 2);
  const auto r = idx.search(qs, 3, 10);
  ASSERT_EQ(r.labels.rows(), 2U);
  ASSERT_EQ(r.labels.dims(), 3U);
  for (std::size_t c = 0; c < 3; ++c) {
    EXPECT_EQ(r.labels.row(1)[c], no_label);
    EXPECT_TRUE(std::isinf(r.distances.row(1)[c]));
  }
}

TEST(Index, AddRejectsBadInputAndLeavesIndexUnchanged) {
  Index idx(small(2, 2));
  const std::vector<float> a{0, 0};
  idx.add(a, 7);
  expect_invalid([&] { idx.add(std::vector<float>{1, 2, 3}, 8); }, "3 dims");
  expect_invalid([&] { idx.add(std::vector<float>{1, std::nanf("")}, 8); }, "not finite");
  expect_invalid([&] { idx.add(std::vector<float>{std::numeric_limits<float>::infinity(), 0}, 8); },
                 "not finite");
  expect_invalid([&] { idx.add(a, 7); }, "duplicate label 7");
  EXPECT_EQ(idx.size(), 1U);
  idx.add(std::vector<float>{1, 1}, 8);
  expect_invalid([&] { idx.add(std::vector<float>{2, 2}, 9); }, "full");
  EXPECT_EQ(idx.size(), 2U);
}

TEST(Index, RejectsVectorsWhoseDistancesCouldOverflow) {
  // Finite but huge values would overflow dot / L2 to inf or NaN (inf + -inf). NaN breaks the
  // (distance, id) ordering; the parent-tree fallback then found no parent and wrote out of
  // bounds (review finding, M2a). Bound: ||v||^2 <= FLT_MAX / 4 keeps every distance finite.
  for (const Metric metric : {Metric::l2, Metric::inner_product, Metric::cosine}) {
    Index idx(small(4, 200, metric));
    const float big = 3e38F;
    expect_invalid([&] { idx.add(std::vector<float>{big, -big, big, -big}, 1); }, "too large");
    expect_invalid([&] { idx.add(std::vector<float>{1e19F, 0, 0, 0}, 1); }, "too large");
    EXPECT_EQ(idx.size(), 0U);
    idx.add(std::vector<float>{1e18F, 1e18F, 1e18F, 1e18F}, 100);  // ||v||^2 = 4e36: allowed
    expect_invalid([&] { (void)idx.search(std::vector<float>{big, 0, 0, 0}, 1, 4); }, "too large");
    Matrix<float> batch(2, 4);
    batch.row(1)[0] = big;
    expect_invalid([&] { idx.add_batch(batch); }, "too large");
    EXPECT_EQ(idx.size(), 1U);
  }
}

TEST(Index, RejectsTheReservedLabel) {
  Index idx(small());
  expect_invalid([&] { idx.add(std::vector<float>{0, 0}, no_label); }, "reserved");
  EXPECT_EQ(idx.size(), 0U);
}

TEST(Index, SearchRejectsBadInput) {
  Index idx(small());
  idx.add(std::vector<float>{0, 0}, 1);
  expect_invalid([&] { (void)idx.search(std::vector<float>{0, 0}, 0, 10); }, "k must be");
  expect_invalid([&] { (void)idx.search(std::vector<float>{0}, 1, 10); }, "1 dims");
  expect_invalid([&] { (void)idx.search(std::vector<float>{0, std::nanf("")}, 1, 10); },
                 "not finite");
  const Matrix<float> qs3(1, 3);
  expect_invalid([&] { (void)idx.search(qs3, 1, 10); }, "3 dims");
  const Matrix<float> qs2(1, 2);
  expect_invalid([&] { (void)idx.search(qs2, 0, 10); }, "k must be");
}

TEST(Index, LabelsRoundTrip) {
  Index idx(small(1, 8));
  const std::vector<std::uint64_t> labels{1000, 5, std::uint64_t{1} << 63U, 42};
  for (std::size_t i = 0; i < labels.size(); ++i) {
    idx.add(std::vector<float>{static_cast<float>(i * 10)}, labels[i]);
  }
  for (std::size_t i = 0; i < labels.size(); ++i) {
    const auto r = idx.search(std::vector<float>{static_cast<float>(i * 10) + 1}, 1, 8);
    ASSERT_EQ(r.size(), 1U);
    EXPECT_EQ(r[0].label, labels[i]);
    EXPECT_FLOAT_EQ(r[0].distance, 1.0F);
  }
}

TEST(Index, KLargerThanSizeAndEfSmallerThanK) {
  Index idx(small(1, 8));
  for (std::uint64_t i = 0; i < 5; ++i) {
    idx.add(std::vector<float>{static_cast<float>(i)}, i);
  }
  const auto r = idx.search(std::vector<float>{0}, 10, 1);  // ef < k: searches with k
  ASSERT_EQ(r.size(), 5U);
  for (std::size_t i = 0; i < 5; ++i) {
    EXPECT_EQ(r[i].label, i);  // closest first
  }
  const Matrix<float> qs(1, 1);
  const auto b = idx.search(qs, 7, 1);
  EXPECT_EQ(b.labels.row(0)[4], 4U);
  EXPECT_EQ(b.labels.row(0)[5], no_label);
  EXPECT_EQ(b.labels.row(0)[6], no_label);
  EXPECT_TRUE(std::isinf(b.distances.row(0)[6]));
}

TEST(Index, AddBatchOffsetsLabelsAndIsAtomic) {
  Index idx(small(2, 6));
  Matrix<float> batch(3, 2);
  for (std::size_t i = 0; i < 3; ++i) {
    batch.row(i)[0] = static_cast<float>(i);
  }
  // Two manual adds, so a batch would take labels 2, 3, 4; label 2 is already used.
  idx.add(std::vector<float>{9, 9}, 0);
  idx.add(std::vector<float>{8, 8}, 2);
  expect_invalid([&] { idx.add_batch(batch); }, "label 2");
  EXPECT_EQ(idx.size(), 2U);

  Index ok(small(2, 6));
  ok.add_batch(batch);
  ok.add_batch(batch);
  EXPECT_EQ(ok.size(), 6U);
  const auto r = ok.search(std::vector<float>{2, 0}, 2, 16);
  ASSERT_EQ(r.size(), 2U);
  EXPECT_EQ(r[0].label, 2U);  // first batch, row 2
  EXPECT_EQ(r[1].label, 5U);  // second batch, row 2 (labels 3..5)

  expect_invalid([&] { ok.add_batch(batch); }, "do not fit");
  const Matrix<float> wrong(1, 3);
  expect_invalid([&] { ok.add_batch(wrong); }, "3 dims");
  Matrix<float> bad(2, 2);
  bad.row(1)[1] = std::nanf("");
  Index fresh(small(2, 6));
  expect_invalid([&] { fresh.add_batch(bad); }, "not finite");
  EXPECT_EQ(fresh.size(), 0U);       // row 0 was valid but nothing was added
  fresh.add_batch(Matrix<float>());  // empty batch: no-op
  EXPECT_EQ(fresh.size(), 0U);
}

TEST(Index, CosineIsScaleInvariant) {
  Index idx(small(2, 8, Metric::cosine));
  idx.add(std::vector<float>{1, 0}, 0);
  idx.add(std::vector<float>{0, 3}, 1);
  idx.add(std::vector<float>{5, 5}, 2);
  for (const float scale : {0.01F, 1.0F, 1000.0F}) {
    const auto r = idx.search(std::vector<float>{0.1F * scale, 1.0F * scale}, 3, 8);
    ASSERT_EQ(r.size(), 3U);
    EXPECT_EQ(r[0].label, 1U);
    EXPECT_EQ(r[1].label, 2U);
    EXPECT_EQ(r[2].label, 0U);
    EXPECT_NEAR(r[0].distance, 1.0F - (1.0F / std::sqrt(1.01F)), 1e-6F);
  }
}

TEST(Index, MatchesBruteForceForEveryMetricWhenExhaustive) {
  for (const Metric metric : {Metric::l2, Metric::inner_product, Metric::cosine}) {
    constexpr std::size_t n = 80;
    Matrix<float> base(n, 4);
    for (std::size_t i = 0; i < n; ++i) {
      for (std::size_t j = 0; j < 4; ++j) {
        base.row(i)[j] = static_cast<float>(((i + 3) * (j + 5) * 7919) % 23) - 11.0F;
      }
    }
    Index idx(small(4, n, metric));
    idx.add_batch(base);
    const auto truth = vindex::brute_force_knn(base, base, 5, metric);
    const auto got = idx.search(base, 5, n);
    for (std::size_t q = 0; q < n; ++q) {
      for (std::size_t c = 0; c < 5; ++c) {
        EXPECT_EQ(got.labels.row(q)[c], truth.ids.row(q)[c])
            << vindex::to_string(metric) << " q" << q << " c" << c;
        EXPECT_NEAR(got.distances.row(q)[c], truth.distances.row(q)[c], 1e-5F);
      }
    }
  }
}

TEST(Index, MoveKeepsContents) {
  Index a(small());
  a.add(std::vector<float>{1, 1}, 3);
  const Index b(std::move(a));
  EXPECT_EQ(b.size(), 1U);
  EXPECT_EQ(b.search(std::vector<float>{1, 1}, 1, 4).at(0).label, 3U);
}

TEST(IndexStats, EmptyIndex) {
  const Index idx(small());
  const IndexStats s = idx.stats();
  EXPECT_EQ(s.size, 0U);
  EXPECT_EQ(s.top_level, 0U);
  EXPECT_EQ(s.parent_fallbacks, 0U);
  EXPECT_TRUE(s.level_counts.empty());
  EXPECT_EQ(s.mean_degree, 0);
}

TEST(IndexStats, MatchesTheGraph) {
  // M = 2 gives mL = 1/ln 2, so 400 inserts reach several levels.
  IndexParams p = small(4, 400);
  p.m = 2;
  Index idx(p);
  Matrix<float> v(400, 4);
  std::uint32_t x = 12345;
  for (std::size_t i = 0; i < v.rows(); ++i) {
    for (float& f : v.row(i)) {
      x = (x * 1664525U) + 1013904223U;  // LCG: deterministic, no <random> state to seed
      f = static_cast<float>(x >> 8U) / static_cast<float>(1U << 24U);
    }
  }
  idx.add_batch(v);
  const IndexStats s = idx.stats();
  const auto& g = IndexInternals::graph(idx);
  EXPECT_EQ(s.size, 400U);
  EXPECT_EQ(s.top_level, g.top_level());
  EXPECT_GE(s.top_level, 2U);
  EXPECT_EQ(s.parent_fallbacks, g.parent_fallbacks());
  ASSERT_EQ(s.level_counts.size(), s.top_level + 1);
  std::size_t total = 0;
  for (std::size_t l = 0; l < s.level_counts.size(); ++l) {
    std::size_t expected = 0;
    for (std::uint32_t id = 0; id < 400; ++id) {
      expected += g.level(id) == l ? 1U : 0U;
    }
    EXPECT_EQ(s.level_counts[l], expected) << "level " << l;
    total += s.level_counts[l];
  }
  EXPECT_EQ(total, s.size);
  EXPECT_GE(s.level_counts.back(), 1U);  // the top level holds the entry point
  std::size_t links = 0;
  for (std::uint32_t id = 0; id < 400; ++id) {
    links += g.neighbors(id, 0).size();
  }
  EXPECT_GT(s.mean_degree, 1);
  EXPECT_DOUBLE_EQ(s.mean_degree, static_cast<double>(links) / 400);
}

TEST(PlannedMemory, MatchesAFullIndex) {
  for (const std::size_t dims : {std::size_t{1}, std::size_t{16}, std::size_t{17}}) {
    for (const std::size_t m : {std::size_t{2}, std::size_t{16}}) {
      IndexParams p = small(dims, 2000);
      p.m = m;
      const vindex::IndexMemory planned = vindex::detail::planned_memory(p);
      Index index(p);
      for (std::size_t i = 0; i < p.capacity; ++i) {
        index.add(std::vector<float>(dims, static_cast<float>(i)), i);
      }
      const vindex::IndexMemory real = index.memory();
      EXPECT_EQ(planned.f32_heap_bytes, real.f32_heap_bytes);
      // Not exact: the upper layers are random.
      EXPECT_NEAR(static_cast<double>(planned.link_bytes), static_cast<double>(real.link_bytes),
                  0.05 * static_cast<double>(real.link_bytes))
          << "dims " << dims << ", m " << m;
    }
  }
}

TEST(PlannedMemory, HugeParametersDoNotWrapAround) {
  IndexParams p = small(std::size_t{1} << 62U, std::size_t{1} << 31U);
  p.m = std::size_t{1} << 29U;
  const vindex::IndexMemory planned = vindex::detail::planned_memory(p);
  EXPECT_EQ(planned.f32_heap_bytes, std::numeric_limits<std::size_t>::max());
  EXPECT_GT(planned.link_bytes, std::size_t{1} << 60U);
}

TEST(IndexStats, CountsParentFallbacks) {
  // Identical vectors with ef_construction 1: the only candidate soon has M0/2 = 2 children,
  // so ADR 0012's full-scan fallback must run, and stats() must report it.
  IndexParams p = small(2, 64);
  p.m = 2;
  p.ef_construction = 1;
  Index idx(p);
  Matrix<float> v(64, 2);
  for (std::size_t i = 0; i < v.rows(); ++i) {
    v.row(i)[0] = 1.0F;
    v.row(i)[1] = 2.0F;
  }
  idx.add_batch(v);
  EXPECT_GT(idx.stats().parent_fallbacks, 0U);
}

TEST(IndexStats, NoFallbacksOnSpreadOutPoints) {
  Index idx(small(2, 64));
  Matrix<float> v(64, 2);
  for (std::size_t i = 0; i < v.rows(); ++i) {
    v.row(i)[0] = static_cast<float>(i);
    v.row(i)[1] = static_cast<float>(i % 7);
  }
  idx.add_batch(v);
  EXPECT_EQ(idx.stats().parent_fallbacks, 0U);
}

}  // namespace

namespace {

TEST(SearchWithStats, MatchesSearchAndCountsWork) {
  Index idx(small(2, 16));
  for (std::uint64_t i = 0; i < 12; ++i) {
    idx.add(std::vector<float>{static_cast<float>(i), static_cast<float>(i % 3)}, 100 + i);
  }
  const std::vector<float> q{4.4F, 1.0F};
  const auto plain = idx.search(q, 3, 8);
  const SearchWithStats counted = idx.search_with_stats(q, 3, 8);
  ASSERT_EQ(counted.neighbors.size(), plain.size());
  for (std::size_t i = 0; i < plain.size(); ++i) {
    EXPECT_EQ(counted.neighbors[i].label, plain[i].label);
    EXPECT_EQ(counted.neighbors[i].distance, plain[i].distance);
  }
  EXPECT_EQ(counted.stats.hops_per_layer.size(), idx.stats().top_level + 1);
  EXPECT_GE(counted.stats.visited, 3U);
  EXPECT_GE(counted.stats.distance_computations, counted.stats.visited);
  // Counted per call: a second call reports the same work, not a running total.
  EXPECT_EQ(idx.search_with_stats(q, 3, 8).stats.distance_computations,
            counted.stats.distance_computations);
}

TEST(SearchWithStats, EmptyIndex) {
  const Index idx(small());
  const SearchWithStats r = idx.search_with_stats(std::vector<float>{0.0F, 0.0F}, 2, 4);
  EXPECT_TRUE(r.neighbors.empty());
  EXPECT_EQ(r.stats.distance_computations, 0U);
  EXPECT_EQ(r.stats.visited, 0U);
  EXPECT_EQ(r.stats.hops_per_layer, (std::vector<std::size_t>{0}));
}

TEST(SearchWithStats, RejectsWhatSearchRejects) {
  Index idx(small());
  idx.add(std::vector<float>{1.0F, 2.0F}, 1);
  const std::vector<float> ok{1.0F, 1.0F};
  EXPECT_THROW((void)idx.search_with_stats(ok, 0, 4), InvalidArgument);
  EXPECT_THROW((void)idx.search(ok, 0, 4), InvalidArgument);
  const std::vector<float> wrong_dims{1.0F, 2.0F, 3.0F};
  EXPECT_THROW((void)idx.search_with_stats(wrong_dims, 1, 4), InvalidArgument);
  const std::vector<float> nan{1.0F, std::numeric_limits<float>::quiet_NaN()};
  EXPECT_THROW((void)idx.search_with_stats(nan, 1, 4), InvalidArgument);
  try {
    (void)idx.search_with_stats(ok, 0, 4);
  } catch (const InvalidArgument& e) {
    EXPECT_NE(std::string(e.what()).find("search_with_stats"), std::string::npos) << e.what();
  }
}

}  // namespace
