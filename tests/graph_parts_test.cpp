// Unit tests for the HNSW building blocks: level generator, visited set, flat link store.
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

#include "graph/level.hpp"
#include "graph/link_store.hpp"
#include "graph/visited.hpp"

namespace {

using vindex::graph::FlatLinkStore;
using vindex::graph::GenerationVisited;
using vindex::graph::LevelGenerator;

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

TEST(GenerationVisited, InsertResetContains) {
  GenerationVisited v(10);
  EXPECT_FALSE(v.contains(3));
  EXPECT_TRUE(v.insert(3));
  EXPECT_FALSE(v.insert(3));
  EXPECT_TRUE(v.contains(3));
  EXPECT_FALSE(v.contains(4));
  v.reset();
  EXPECT_FALSE(v.contains(3));
  EXPECT_TRUE(v.insert(3));
}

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

TEST(GenerationVisited, ResizeKeepsExistingStamps) {
  GenerationVisited v(2);
  EXPECT_TRUE(v.insert(1));
  v.resize(8);
  EXPECT_TRUE(v.contains(1));
  EXPECT_TRUE(v.insert(7));
}

TEST(FlatLinkStore, Layer0BlocksAreIsolated) {
  FlatLinkStore s(4, 2, 4);
  for (std::uint32_t id = 0; id < 4; ++id) {
    s.add_node(id, 0);
  }
  const std::vector<std::uint32_t> full{1, 2, 3, 0};
  s.set_neighbors(1, 0, full);
  s.set_neighbors(2, 0, std::vector<std::uint32_t>{3});
  EXPECT_TRUE(s.neighbors(0, 0).empty());
  EXPECT_EQ(std::vector<std::uint32_t>(s.neighbors(1, 0).begin(), s.neighbors(1, 0).end()), full);
  ASSERT_EQ(s.neighbors(2, 0).size(), 1U);
  EXPECT_EQ(s.neighbors(2, 0)[0], 3U);
  EXPECT_TRUE(s.neighbors(3, 0).empty());
  // Shrinking a list really shrinks it.
  s.set_neighbors(1, 0, std::vector<std::uint32_t>{2});
  EXPECT_EQ(s.neighbors(1, 0).size(), 1U);
}

TEST(FlatLinkStore, UpperLayersPerNode) {
  FlatLinkStore s(3, 2, 4);
  s.add_node(0, 2);
  s.add_node(1, 0);
  s.add_node(2, 1);
  EXPECT_EQ(s.max_degree(0), 4U);
  EXPECT_EQ(s.max_degree(1), 2U);
  s.set_neighbors(0, 2, std::vector<std::uint32_t>{2});
  s.set_neighbors(0, 1, std::vector<std::uint32_t>{2});
  s.set_neighbors(2, 1, std::vector<std::uint32_t>{0});
  EXPECT_EQ(s.neighbors(0, 2).size(), 1U);
  EXPECT_EQ(s.neighbors(2, 1)[0], 0U);
  EXPECT_TRUE(s.neighbors(0, 0).empty());
}

}  // namespace
