// M4: per-search counters (search with a Stats policy), prefetch policies and link-store memory.
#include <gtest/gtest.h>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>
#include <vector>

#include "graph/hnsw.hpp"
#include "graph_test_access.hpp"
#include "index_core.hpp"
#include "vindex/index.hpp"
#include "vindex/matrix.hpp"

namespace {

using vindex::Matrix;
using vindex::Metric;
using vindex::graph::AllNeighborsPrefetch;
using vindex::graph::FlatLinkStore;
using vindex::graph::GenerationVisited;
using vindex::graph::GraphParams;
using vindex::graph::GraphTestAccess;
using vindex::graph::HnswGraph;
using vindex::graph::NestedLinkStore;
using vindex::graph::NextNeighborPrefetch;
using vindex::graph::NoPrefetch;
using vindex::graph::NoStats;
using vindex::graph::SearchCounters;

// Plain search pays nothing: NoStats has no state, and the prefetch policy adds no members.
static_assert(std::is_empty_v<NoStats>);
static_assert(sizeof(HnswGraph<FlatLinkStore, GenerationVisited>) ==
              sizeof(HnswGraph<FlatLinkStore, GenerationVisited, NextNeighborPrefetch>));
static_assert(sizeof(HnswGraph<FlatLinkStore, GenerationVisited>) ==
              sizeof(HnswGraph<FlatLinkStore, GenerationVisited, AllNeighborsPrefetch>));

constexpr GraphParams line_params{.capacity = 6,
                                  .m = 2,
                                  .m0 = 4,
                                  .ef_construction = 8,
                                  .seed = 1,
                                  .metric = Metric::l2,
                                  .child_cap = 0};

// Six points on a line (vector i = {i}). Layer 1 holds 0 <-> 3; layer 0 is the chain 0-1-2-3-4-5.
Matrix<float> line_vectors() {
  Matrix<float> v(6, 1);
  for (std::size_t i = 0; i < 6; ++i) {
    v.row(i)[0] = static_cast<float>(i);
  }
  return v;
}

template <class G>
G line_graph() {
  G g(line_params);
  GraphTestAccess::hand_build(g,
                              {{.level = 1, .lists = {{1}, {3}}},
                               {.level = 0, .lists = {{0, 2}}},
                               {.level = 0, .lists = {{1, 3}}},
                               {.level = 1, .lists = {{2, 4}, {0}}},
                               {.level = 0, .lists = {{3, 5}}},
                               {.level = 0, .lists = {{4}}}},
                              0);
  return g;
}

template <class P>
class StatsByPrefetch : public ::testing::Test {};
using PrefetchPolicies = ::testing::Types<NoPrefetch, NextNeighborPrefetch, AllNeighborsPrefetch>;
TYPED_TEST_SUITE(StatsByPrefetch, PrefetchPolicies);

// Query 4.2, k 1, ef 2, traced by hand:
//  entry 0 (1 distance). Layer 1 greedy: scan 0's list {3} -> move to 3; scan 3's list {0} -> stay
//  (2 hops, 2 distances). Layer 0 from 3 (visited 3): pop 3, scan {2, 4} (2 new, 2 distances);
//  pop 4, scan {3, 5} (5 new, 1 distance); pop 5, scan {4} (nothing new); next candidate 2 is
//  farther than the worst result 5 -> stop (3 hops). Totals: 6 distances, 4 visited, hops {3, 2}.
TYPED_TEST(StatsByPrefetch, ExactCountsOnAHandBuiltGraph) {
  const Matrix<float> v = line_vectors();
  const auto g = line_graph<HnswGraph<FlatLinkStore, GenerationVisited, TypeParam>>();
  const std::vector<float> q{4.2F};
  SearchCounters c;
  const auto found = g.search(q, 1, 2, v, c);
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].second, 4U);
  EXPECT_EQ(c.distance_computations, 6U);
  EXPECT_EQ(c.visited, 4U);
  EXPECT_EQ(c.hops_per_layer, (std::vector<std::size_t>{3, 2}));
  EXPECT_EQ(g.search(q, 1, 2, v), found);  // the plain search returns the same

  // A second search through the same counters starts from zero.
  const auto again = g.search(q, 1, 2, v, c);
  EXPECT_EQ(again, found);
  EXPECT_EQ(c.distance_computations, 6U);
}

TEST(SearchCounters, EmptyGraphCountsNothing) {
  const HnswGraph<FlatLinkStore, GenerationVisited> g(line_params);
  const Matrix<float> v = line_vectors();
  SearchCounters c;
  c.distance_computations = 99;  // stale values are reset by begin()
  EXPECT_TRUE(g.search(std::vector<float>{1.0F}, 3, 3, v, c).empty());
  EXPECT_EQ(c.distance_computations, 0U);
  EXPECT_EQ(c.visited, 0U);
  EXPECT_EQ(c.hops_per_layer, (std::vector<std::size_t>{0}));
}

TEST(SearchCounters, ExhaustiveSearchVisitsEveryNode) {
  // With ef >= size every node on layer 0 is visited once and computed once (the entry point's
  // distance is computed before layer 0 and not again).
  const Matrix<float> v = line_vectors();
  const auto g = line_graph<HnswGraph<FlatLinkStore, GenerationVisited>>();
  SearchCounters c;
  const auto found = g.search(std::vector<float>{0.4F}, 6, 6, v, c);
  EXPECT_EQ(found.size(), 6U);
  EXPECT_EQ(c.visited, 6U);
  EXPECT_EQ(c.hops_per_layer.at(0), 6U);
}

// ---- link-store memory ----------------------------------------------------------------------

using Ids = std::vector<std::uint32_t>;

TEST(LinkStoreMemory, FlatIsTheBlockArrayPlusUpperLists) {
  FlatLinkStore s(4, 2, 4);  // capacity 4, M 2, M0 4: 4 blocks of 1 + 4 words, 4 pointers
  const std::size_t fixed = 4 * ((5 * sizeof(std::uint32_t)) + sizeof(void*));
  EXPECT_EQ(s.memory_bytes(), fixed);
  s.add_node(0, 0);  // layer 0 lives in the block array: no new allocation
  s.set_neighbors(0, 0, Ids{1, 2, 3});
  EXPECT_EQ(s.memory_bytes(), fixed);
  s.add_node(1, 2);  // one vector of 2 blocks of 1 + M words, whatever the lists hold
  const std::size_t upper = sizeof(Ids) + (6 * sizeof(std::uint32_t));
  EXPECT_EQ(s.memory_bytes(), fixed + upper);
  s.set_neighbors(1, 1, Ids{0, 2});
  EXPECT_EQ(s.memory_bytes(), fixed + upper);
  s.add_node(1, 1);  // again, after a failed insert: the old block is gone
  EXPECT_EQ(s.memory_bytes(), fixed + sizeof(Ids) + (3 * sizeof(std::uint32_t)));
  s.add_node(1, 0);
  EXPECT_EQ(s.memory_bytes(), fixed);
}

TEST(LinkStoreMemory, NestedIsEveryPerNodeList) {
  NestedLinkStore s(3, 2, 4);
  const std::size_t tables = 3 * sizeof(std::vector<std::vector<std::uint32_t>>);
  EXPECT_EQ(s.memory_bytes(), tables);
  s.add_node(0, 1);  // a table of 2 lists (layers 0 and 1)
  s.set_neighbors(0, 0, Ids{1, 2, 3});
  s.set_neighbors(0, 1, Ids{2});
  s.add_node(1, 0);  // a table of 1 list
  s.set_neighbors(1, 0, Ids{0, 2});
  EXPECT_EQ(s.memory_bytes(),
            tables + (3 * sizeof(std::vector<std::uint32_t>)) + (6 * sizeof(std::uint32_t)));
}

TEST(LinkStoreMemory, GraphReportsItsStore) {
  const auto g = line_graph<HnswGraph<NestedLinkStore, GenerationVisited>>();
  NestedLinkStore same(6, 2, 4);
  for (std::uint32_t id = 0; id < 6; ++id) {
    same.add_node(id, g.level(id));
    for (std::size_t lc = 0; lc <= g.level(id); ++lc) {
      same.set_neighbors(id, lc, g.neighbors(id, lc));
    }
  }
  EXPECT_EQ(g.links_bytes(), same.memory_bytes());
}

}  // namespace

// ---- the plain path counts nothing (M4a acceptance criterion) ----

namespace {

using vindex::graph::Candidate;

// The graph's own plain search() is pinned to NoStats.
static_assert(std::same_as<HnswGraph<FlatLinkStore, GenerationVisited>::PlainStats, NoStats>);
// Index is a pimpl: its size does not depend on the graph type or anything M4 added.
static_assert(sizeof(vindex::Index) == sizeof(void*));

// Records which search overload IndexCore calls; the counting overload accepts only
// SearchCounters, so a NoStats (or any other) instantiation there fails to compile.
struct SpyGraph : vindex::DefaultGraph {
  using DefaultGraph = vindex::DefaultGraph;
  using DefaultGraph::DefaultGraph;
  static inline int plain = 0;
  static inline int counting = 0;
  [[nodiscard]] std::vector<Candidate> search(std::span<const float> q, std::size_t k,
                                              std::size_t ef, const Matrix<float>& vectors) const {
    ++plain;
    return DefaultGraph::search(q, k, ef, vectors);
  }
  template <class Stats>
  [[nodiscard]] std::vector<Candidate> search(std::span<const float> q, std::size_t k,
                                              std::size_t ef, const Matrix<float>& vectors,
                                              Stats& stats) const {
    static_assert(std::same_as<Stats, SearchCounters>, "only search_with_stats counts");
    ++counting;
    return DefaultGraph::search(q, k, ef, vectors, stats);
  }
  // IndexCore searches codes once quantized; these keep the int8 calls visible through the spy.
  [[nodiscard]] std::vector<Candidate> search(std::span<const std::int8_t> q, std::size_t k,
                                              std::size_t ef,
                                              const Matrix<std::int8_t>& codes) const {
    return DefaultGraph::search(q, k, ef, codes);
  }
  template <class Stats>
  [[nodiscard]] std::vector<Candidate> search(std::span<const std::int8_t> q, std::size_t k,
                                              std::size_t ef, const Matrix<std::int8_t>& codes,
                                              Stats& stats) const {
    return DefaultGraph::search(q, k, ef, codes, stats);
  }
  // Once vectors have been removed: counting is still only for search_with_stats.
  template <class Rows, class Stats, class Accept>
  [[nodiscard]] std::vector<Candidate> search(vindex::graph::RowOf<Rows> q, std::size_t k,
                                              std::size_t ef, const Rows& vectors, Stats& stats,
                                              const Accept& accept) const {
    ++(std::same_as<Stats, SearchCounters> ? counting : plain);
    return DefaultGraph::search(q, k, ef, vectors, stats, accept);
  }
};

TEST(PlainSearchPath, IndexSearchNeverCounts) {
  vindex::detail::IndexCore<SpyGraph> index(
      vindex::IndexParams{.dims = 2, .m = 4, .ef_construction = 8, .capacity = 4});
  for (std::uint64_t i = 0; i < 4; ++i) {
    const std::vector<float> v{static_cast<float>(i), 0.0F};
    index.add(v, i);
  }
  SpyGraph::plain = 0;
  SpyGraph::counting = 0;
  const std::vector<float> q{1.2F, 0.0F};
  (void)index.search(q, 2, 4);
  EXPECT_EQ(SpyGraph::plain, 1);
  EXPECT_EQ(SpyGraph::counting, 0);
  const Matrix<float> qs(3, 2);
  (void)index.search(qs, 2, 4);  // batch search: plain too
  EXPECT_EQ(SpyGraph::plain, 4);
  EXPECT_EQ(SpyGraph::counting, 0);
  const auto r = index.search_with_stats(q, 2, 4);
  EXPECT_EQ(SpyGraph::plain, 4);
  EXPECT_EQ(SpyGraph::counting, 1);
  EXPECT_EQ(r.neighbors.front().label, 1U);
  index.remove(1);
  EXPECT_EQ(index.search(q, 1, 4).front().label, 2U);
  EXPECT_EQ(SpyGraph::plain, 5);
  EXPECT_EQ(SpyGraph::counting, 1);
  EXPECT_EQ(index.search_with_stats(q, 1, 4).neighbors.front().label, 2U);
  EXPECT_EQ(SpyGraph::counting, 2);
}

}  // namespace
