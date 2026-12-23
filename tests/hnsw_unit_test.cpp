// Unit tests for the HNSW graph internals: the neighbour heuristic, parent selection (ADR 0012),
// search on small hand-made data.
#include <gtest/gtest.h>

#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "graph/hnsw.hpp"
#include "graph_invariants.hpp"
#include "graph_test_access.hpp"
#include "vindex/brute_force.hpp"

namespace {

using vindex::Matrix;
using vindex::Metric;
using vindex::graph::Candidate;
using vindex::graph::FlatLinkStore;
using vindex::graph::GenerationVisited;
using vindex::graph::GraphParams;
using vindex::graph::no_parent;
using vindex::graph::select_neighbors;
using Graph = vindex::graph::HnswGraph<FlatLinkStore, GenerationVisited>;

Matrix<float> points(const std::vector<std::vector<float>>& rows) {
  Matrix<float> m(rows.size(), rows.front().size());
  for (std::size_t i = 0; i < rows.size(); ++i) {
    for (std::size_t j = 0; j < rows[i].size(); ++j) {
      m.row(i)[j] = rows[i][j];
    }
  }
  return m;
}

// Squared L2 between two rows.
auto row_dist(const Matrix<float>& m) {
  return [&m](std::uint32_t a, std::uint32_t b) {
    float s = 0;
    for (std::size_t j = 0; j < m.dims(); ++j) {
      const float d = m.row(a)[j] - m.row(b)[j];
      s += d * d;
    }
    return s;
  };
}

std::vector<Candidate> sorted_from(const Matrix<float>& m, std::uint32_t base,
                                   const std::vector<std::uint32_t>& ids) {
  std::vector<Candidate> c;
  c.reserve(ids.size());
  for (const std::uint32_t id : ids) {
    c.emplace_back(row_dist(m)(base, id), id);
  }
  std::ranges::sort(c);
  return c;
}

// Base 0 at the origin. 1 at (1,0); 2 at (2,0) is "behind" 1 (closer to 1 than to 0);
// 3 at (0,1.5) is in a different direction.
Matrix<float> fan() { return points({{0, 0}, {1, 0}, {2, 0}, {0, 1.5F}}); }

TEST(SelectNeighbors, DropsShadowedKeepsDiverse) {
  const auto m = fan();
  const auto c = sorted_from(m, 0, {1, 2, 3});
  const auto kept = select_neighbors(std::span<const Candidate>(c), 2, {}, row_dist(m));
  EXPECT_EQ(kept, (std::vector<std::uint32_t>{1, 3}));  // 2 is shadowed by 1
}

TEST(SelectNeighbors, StopsAtMax) {
  const auto m = fan();
  const auto c = sorted_from(m, 0, {1, 2, 3});
  const auto kept = select_neighbors(std::span<const Candidate>(c), 1, {}, row_dist(m));
  EXPECT_EQ(kept, (std::vector<std::uint32_t>{1}));
}

TEST(SelectNeighbors, KeepsAllWhenNoMoreThanMax) {
  const auto m = fan();
  const auto c = sorted_from(m, 0, {1, 2, 3});
  const auto kept = select_neighbors(std::span<const Candidate>(c), 3, {}, row_dist(m));
  EXPECT_EQ(kept, (std::vector<std::uint32_t>{1, 3, 2}));  // hnswlib: < max candidates, keep all
}

TEST(SelectNeighbors, ProtectedKeptFirstEvenWhenShadowed) {
  const auto m = fan();
  const auto c = sorted_from(m, 0, {1, 2, 3});
  const std::vector<std::uint32_t> protect{2};
  const auto kept = select_neighbors(std::span<const Candidate>(c), 2, protect, row_dist(m));
  // 2 is kept although 1 would shadow it; 1 is then checked against 2: |1-2|^2 = 1 = |1-0|^2,
  // not strictly closer, so 1 is kept and the list is full.
  EXPECT_EQ(kept, (std::vector<std::uint32_t>{2, 1}));
}

TEST(SelectNeighbors, ProtectedFillsAllSlots) {
  const auto m = fan();
  const auto c = sorted_from(m, 0, {1, 2, 3});
  const std::vector<std::uint32_t> protect{3, 2};
  const auto kept = select_neighbors(std::span<const Candidate>(c), 2, protect, row_dist(m));
  EXPECT_EQ(kept, (std::vector<std::uint32_t>{3, 2}));
}

GraphParams params(std::size_t capacity, std::size_t m, std::size_t cap = 0) {
  return {.capacity = capacity,
          .m = m,
          .m0 = 2 * m,
          .ef_construction = 32,
          .seed = 1,
          .metric = Metric::l2,
          .child_cap = cap};
}

TEST(HnswGraph, EntryPointWordKeepsIdAndLevelApart) {
  Graph g(params(4, 2));
  using Entry = std::pair<std::uint32_t, std::size_t>;
  for (const Entry& e :
       {Entry{0, 0}, Entry{0xFFFFFFFEU, 0}, Entry{0, 255}, Entry{0xFFFFFFFEU, 255}}) {
    EXPECT_EQ(vindex::graph::GraphTestAccess::repack(g, e.first, e.second), e);
  }
}

TEST(HnswGraph, EmptySearch) {
  const Graph g(params(4, 2));
  const Matrix<float> v(4, 2);
  EXPECT_TRUE(g.search(v.row(0), 3, 10, v).empty());
}

TEST(HnswGraph, FirstNodeIsEntryAndRoot) {
  Graph g(params(4, 2));
  const auto v = fan();
  g.insert(0, v);
  EXPECT_EQ(g.size(), 1U);
  EXPECT_EQ(g.entry_point(), 0U);
  EXPECT_EQ(g.parent(0), no_parent);
  const auto r = g.search(v.row(2), 5, 10, v);
  ASSERT_EQ(r.size(), 1U);
  EXPECT_EQ(r[0].second, 0U);
}

TEST(HnswGraph, ParentIsNearestAndLinksBothWays) {
  Graph g(params(4, 2));
  const auto v = fan();
  for (std::uint32_t i = 0; i < 4; ++i) {
    g.insert(i, v);
  }
  // 2 at (2,0): nearest existing node when inserted is 1.
  EXPECT_EQ(g.parent(2), 1U);
  const auto has = [&](std::uint32_t a, std::uint32_t b) {
    const auto n = g.neighbors(a, 0);
    return std::ranges::find(n, b) != n.end();
  };
  for (std::uint32_t i = 1; i < 4; ++i) {
    EXPECT_TRUE(has(i, g.parent(i))) << i;
    EXPECT_TRUE(has(g.parent(i), i)) << i;
  }
}

TEST(HnswGraph, ParentFallbackWhenCandidatesAreFull) {
  // child_cap = 1 makes the tree a path: when node i is inserted, i - 1 is the only node below
  // the cap, so parent(i) must be i - 1. With heavy duplication and ef_construction = 32 < n,
  // i - 1 is often not among the candidates, so the full-scan fallback must run.
  constexpr std::uint32_t n = 40;
  Matrix<float> v(n, 2);
  for (std::uint32_t i = 0; i < n; ++i) {
    v.row(i)[0] = static_cast<float>(i % 3);
  }
  Graph g(params(n, 2, 1));
  for (std::uint32_t i = 0; i < n; ++i) {
    g.insert(i, v);
    ASSERT_EQ(vindex::test::check_invariants(g), "") << "after inserting " << i;
    if (i > 0) {
      EXPECT_EQ(g.parent(i), i - 1);
    }
  }
  EXPECT_GT(g.parent_fallbacks(), 0U);  // the fallback path really ran
}

TEST(HnswGraph, NoFallbackWhenCandidatesHaveRoom) {
  // Default cap (M0 / 2) and distinct points: the closest candidate always has room.
  constexpr std::uint32_t n = 30;
  Matrix<float> v(n, 1);
  for (std::uint32_t i = 0; i < n; ++i) {
    v.row(i)[0] = static_cast<float>(i);
  }
  Graph g(params(n, 4));
  for (std::uint32_t i = 0; i < n; ++i) {
    g.insert(i, v);
  }
  EXPECT_EQ(g.parent_fallbacks(), 0U);
  EXPECT_EQ(vindex::test::check_invariants(g), "");
}

TEST(HnswGraph, ExhaustiveSearchEqualsBruteForce) {
  constexpr std::uint32_t n = 60;
  Matrix<float> v(n, 3);
  for (std::uint32_t i = 0; i < n; ++i) {
    for (std::size_t j = 0; j < 3; ++j) {
      v.row(i)[j] = static_cast<float>((std::size_t{i} * 7 + j * 13) % 11);
    }
  }
  Graph g(params(n, 2));
  for (std::uint32_t i = 0; i < n; ++i) {
    g.insert(i, v);
  }
  const auto bf = vindex::brute_force_knn(v, v, 10, Metric::l2);
  for (std::uint32_t q = 0; q < n; ++q) {
    const auto r = g.search(v.row(q), 10, n, v);
    ASSERT_EQ(r.size(), 10U);
    for (std::size_t i = 0; i < 10; ++i) {
      EXPECT_EQ(r[i].second, bf.ids.row(q)[i]) << "q " << q << " rank " << i;
      EXPECT_EQ(r[i].first, bf.distances.row(q)[i]);
    }
  }
}

}  // namespace
