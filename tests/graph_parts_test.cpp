// Unit tests for the HNSW building blocks: level generator, the visited sets, the link stores.
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "graph/level.hpp"
#include "graph/link_store.hpp"
#include "graph/policies.hpp"
#include "graph/visited.hpp"

namespace {

using vindex::graph::BitsetVisited;
using vindex::graph::FlatLinkStore;
using vindex::graph::GenerationVisited;
using vindex::graph::LevelGenerator;
using vindex::graph::NestedLinkStore;
using vindex::graph::UnorderedSetVisited;

TEST(LevelGenerator, MatchesGeometricDistribution) {
  // P(level >= L) = M^-L, so P(level >= 1) = 1/M and E[level] = 1/(M - 1).
  for (const double m : {2.0, 16.0, 32.0}) {
    LevelGenerator gen(42, 1.0 / std::log(m));
    constexpr int draws = 200'000;
    double sum = 0.0;
    int above0 = 0;
    int above1 = 0;
    for (int i = 0; i < draws; ++i) {
      const std::size_t l = gen.next();
      sum += static_cast<double>(l);
      above0 += l >= 1 ? 1 : 0;
      above1 += l >= 2 ? 1 : 0;
    }
    // Tolerances are ~5 standard errors at 200K draws.
    EXPECT_NEAR(above0 / double{draws}, 1.0 / m, 0.005) << "M=" << m;
    EXPECT_NEAR(above1 / double{draws}, 1.0 / (m * m), 0.004) << "M=" << m;
    EXPECT_NEAR(sum / draws, 1.0 / (m - 1.0), 0.01) << "M=" << m;
  }
}

TEST(LevelGenerator, SameSeedSameSequence) {
  LevelGenerator a(7, 1.0 / std::log(16.0));
  LevelGenerator b(7, 1.0 / std::log(16.0));
  LevelGenerator c(8, 1.0 / std::log(16.0));
  std::vector<std::size_t> va;
  std::vector<std::size_t> vb;
  std::vector<std::size_t> vc;
  for (int i = 0; i < 1000; ++i) {
    va.push_back(a.next());
    vb.push_back(b.next());
    vc.push_back(c.next());
  }
  EXPECT_EQ(va, vb);
  EXPECT_NE(va, vc);
}

// ---- visited sets: every implementation must behave identically (ADR 0001) ----

template <class V>
class VisitedSetTest : public ::testing::Test {};
using VisitedSets = ::testing::Types<GenerationVisited, BitsetVisited, UnorderedSetVisited>;
TYPED_TEST_SUITE(VisitedSetTest, VisitedSets);

TYPED_TEST(VisitedSetTest, InsertResetContains) {
  TypeParam v(10);
  EXPECT_FALSE(v.contains(3));
  EXPECT_TRUE(v.insert(3));
  EXPECT_FALSE(v.insert(3));
  EXPECT_TRUE(v.contains(3));
  EXPECT_FALSE(v.contains(4));
  v.reset();
  EXPECT_FALSE(v.contains(3));
  EXPECT_TRUE(v.insert(3));
}

TYPED_TEST(VisitedSetTest, ManyResetsAndWordBoundaries) {
  // 200 ids span several 64-bit words (bitset) and the ids on either side of each boundary.
  constexpr std::uint32_t n = 200;
  TypeParam v(n);
  for (int round = 0; round < 50; ++round) {
    v.reset();
    for (std::uint32_t id = 0; id < n; ++id) {
      ASSERT_FALSE(v.contains(id)) << "round " << round << " id " << id;
    }
    // Mark a round-dependent subset, then check exactly that subset is visited.
    for (std::uint32_t id = static_cast<std::uint32_t>(round) % 3; id < n; id += 3) {
      ASSERT_TRUE(v.insert(id));
    }
    for (std::uint32_t id = 0; id < n; ++id) {
      const bool marked = id % 3 == static_cast<std::uint32_t>(round) % 3;
      ASSERT_EQ(v.contains(id), marked) << "round " << round << " id " << id;
      ASSERT_EQ(v.insert(id), !marked);
    }
  }
}

TYPED_TEST(VisitedSetTest, ExactCapacityAndWordEdges) {
  // Capacity 65: ids 63 and 64 straddle a 64-bit word edge; 64 is the last valid id.
  TypeParam v(65);
  for (const std::uint32_t id : {0U, 63U, 64U}) {
    EXPECT_TRUE(v.insert(id)) << id;
    EXPECT_FALSE(v.insert(id)) << id;
  }
  EXPECT_FALSE(v.contains(1));
  EXPECT_FALSE(v.contains(62));
  v.reset();
  for (const std::uint32_t id : {0U, 63U, 64U}) {
    EXPECT_FALSE(v.contains(id)) << id;
  }
}

TEST(BitsetVisited, KeepsTheExactCapacity) {
  // Words round up to 64 bits, but the valid id range (asserted) is exactly [0, capacity).
  EXPECT_EQ(BitsetVisited(65).capacity(), 65U);
  EXPECT_EQ(BitsetVisited(0).capacity(), 0U);
}

static_assert(vindex::graph::VisitedSet<GenerationVisited>);
static_assert(vindex::graph::VisitedSet<BitsetVisited>);
static_assert(vindex::graph::VisitedSet<UnorderedSetVisited>);

TEST(GenerationVisited, EpochWrapClearsStaleStamps) {
  GenerationVisited v(4);
  v.set_epoch_for_testing(std::numeric_limits<std::uint32_t>::max() - 1);
  EXPECT_TRUE(v.insert(0));  // stamp = max - 1
  v.reset();                 // epoch = max
  EXPECT_TRUE(v.insert(1));  // stamp = max
  v.reset();                 // wraps: stamps cleared, epoch = 1
  for (std::uint32_t id = 0; id < 4; ++id) {
    EXPECT_FALSE(v.contains(id)) << id;
  }
  EXPECT_TRUE(v.insert(0));
  EXPECT_TRUE(v.insert(1));
  // Many resets later, epoch 1's stamps must not reappear as visited.
  for (int i = 0; i < 5; ++i) {
    v.reset();
    EXPECT_FALSE(v.contains(0));
  }
}

// ---- link stores: both layouts must behave identically (ADR 0001) ----

template <class S>
class LinkStoreTest : public ::testing::Test {};
using LinkStores = ::testing::Types<FlatLinkStore, NestedLinkStore>;
TYPED_TEST_SUITE(LinkStoreTest, LinkStores);

std::vector<std::uint32_t> as_vector(const vindex::graph::NeighborRange auto& s) {
  return {s.begin(), s.end()};
}

TYPED_TEST(LinkStoreTest, Layer0ListsAreIsolated) {
  TypeParam s(4, 2, 4);
  for (std::uint32_t id = 0; id < 4; ++id) {
    s.add_node(id, 0);
  }
  const std::vector<std::uint32_t> full{1, 2, 3, 0};
  s.set_neighbors(1, 0, full);
  s.set_neighbors(2, 0, std::vector<std::uint32_t>{3});
  EXPECT_TRUE(s.neighbors(0, 0).empty());
  EXPECT_EQ(as_vector(s.neighbors(1, 0)), full);
  EXPECT_EQ(as_vector(s.neighbors(2, 0)), (std::vector<std::uint32_t>{3}));
  EXPECT_TRUE(s.neighbors(3, 0).empty());
  s.set_neighbors(1, 0, std::vector<std::uint32_t>{2});  // shrinking really shrinks
  EXPECT_EQ(as_vector(s.neighbors(1, 0)), (std::vector<std::uint32_t>{2}));
  s.reserve_neighbors(3, 0, 2);
  s.replace_neighbors(3, 0, std::vector<std::uint32_t>{0, 1});
  EXPECT_EQ(as_vector(s.neighbors(3, 0)), (std::vector<std::uint32_t>{0, 1}));
}

TYPED_TEST(LinkStoreTest, UpperLayersPerNode) {
  TypeParam s(3, 2, 4);
  s.add_node(0, 2);
  s.add_node(1, 0);
  s.add_node(2, 1);
  EXPECT_EQ(s.max_degree(0), 4U);
  EXPECT_EQ(s.max_degree(1), 2U);
  s.set_neighbors(0, 2, std::vector<std::uint32_t>{2});
  s.set_neighbors(0, 1, std::vector<std::uint32_t>{2});
  s.set_neighbors(2, 1, std::vector<std::uint32_t>{0});
  EXPECT_EQ(as_vector(s.neighbors(0, 2)), (std::vector<std::uint32_t>{2}));
  EXPECT_EQ(as_vector(s.neighbors(2, 1)), (std::vector<std::uint32_t>{0}));
  EXPECT_TRUE(s.neighbors(0, 0).empty());
  EXPECT_TRUE(s.neighbors(2, 0).empty());
}

TYPED_TEST(LinkStoreTest, AddNodeAgainResetsLists) {
  // After a failed insert the graph calls add_node for the same id again, maybe at a different
  // level; no list from the first attempt may survive at the levels the node now has.
  TypeParam s(2, 2, 4);
  s.add_node(0, 0);
  s.add_node(1, 2);
  s.set_neighbors(1, 0, std::vector<std::uint32_t>{0});
  s.set_neighbors(1, 2, std::vector<std::uint32_t>{0});
  s.add_node(1, 1);
  EXPECT_TRUE(s.neighbors(1, 0).empty());
  EXPECT_TRUE(s.neighbors(1, 1).empty());
  s.add_node(1, 3);
  for (std::size_t level = 0; level <= 3; ++level) {
    EXPECT_TRUE(s.neighbors(1, level).empty()) << level;
  }
}

static_assert(vindex::graph::LinkStore<FlatLinkStore>);
static_assert(vindex::graph::LinkStore<NestedLinkStore>);

}  // namespace
