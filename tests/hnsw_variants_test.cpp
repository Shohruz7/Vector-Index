// ADR 0001: every (link store, visited set) combination, and both prefetch policies (M4), must be
// an exact equivalent of the default. Same inputs, same seed -> same levels, same tree, same
// neighbour lists in the same order, identical (==) search results at every ef, and identical
// per-search counters. M4 then measures only their cost.
#include <gtest/gtest.h>
// rapidcheck/gtest.h requires gtest.h first.
#include <rapidcheck/gtest.h>

#include <cstddef>
#include <cstdint>
#include <format>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "distance/distance.hpp"
#include "graph/hnsw.hpp"
#include "graph_compare.hpp"
#include "hnsw_case.hpp"

namespace {

using vindex::Matrix;
using vindex::Metric;
using vindex::graph::AllNeighborsPrefetch;
using vindex::graph::BitsetVisited;
using vindex::graph::FlatLinkStore;
using vindex::graph::GenerationVisited;
using vindex::graph::GraphParams;
using vindex::graph::HnswGraph;
using vindex::graph::NestedLinkStore;
using vindex::graph::NextNeighborPrefetch;
using vindex::graph::UnorderedSetVisited;
using Reference = HnswGraph<FlatLinkStore, GenerationVisited>;
using vindex::test::Probe;

// Builds the seven non-default combinations and diffs each against the default; returns the first
// failure, or "".
std::string compare_all_variants(const GraphParams& params, const Matrix<float>& data,
                                 const std::vector<Probe>& probes) {
  const auto ref = vindex::test::build_graph<Reference>(params, data);
  std::string err;
  auto check = [&]<class G>(const char* name) {
    if (err.empty()) {
      const std::string e =
          vindex::test::graph_diff(ref, vindex::test::build_graph<G>(params, data), data, probes);
      if (!e.empty()) {
        err = std::format("{}: {}", name, e);
      }
    }
  };
  check.template operator()<HnswGraph<FlatLinkStore, BitsetVisited>>("Flat+Bitset");
  check.template operator()<HnswGraph<FlatLinkStore, UnorderedSetVisited>>("Flat+UnorderedSet");
  check.template operator()<HnswGraph<NestedLinkStore, GenerationVisited>>("Nested+Generation");
  check.template operator()<HnswGraph<NestedLinkStore, BitsetVisited>>("Nested+Bitset");
  check.template operator()<HnswGraph<NestedLinkStore, UnorderedSetVisited>>("Nested+UnorderedSet");
  check.template operator()<HnswGraph<FlatLinkStore, GenerationVisited, NextNeighborPrefetch>>(
      "Flat+Generation+NextNeighborPrefetch");
  check.template operator()<HnswGraph<FlatLinkStore, GenerationVisited, AllNeighborsPrefetch>>(
      "Flat+Generation+AllNeighborsPrefetch");
  return err;
}

RC_GTEST_PROP(HnswVariants, AllCombinationsAreIdentical, ()) {
  const vindex::test::Case c = vindex::test::gen_case();
  const std::size_t k = *rc::gen::inRange<std::size_t>(1, c.n + 3);
  auto extra = *rc::gen::container<std::vector<float>>(
      c.dims, rc::gen::map(rc::gen::inRange(-3, 4), [](int v) { return static_cast<float>(v); }));
  if (c.metric == Metric::cosine) {
    vindex::distance::normalize(extra);
  }
  const std::vector<std::vector<float>> queries{
      {c.data.row(0).begin(), c.data.row(0).end()},
      {c.data.row(c.n - 1).begin(), c.data.row(c.n - 1).end()},
      extra};
  std::vector<Probe> probes;
  for (const auto& q : queries) {
    // k = 1 with ef 1 and 2: a really narrow beam, where traversal order matters most.
    // (search uses max(ef, k), so ef < k would just be ef = k.)
    const std::size_t one = 1;
    for (const auto& [kk, ef] : {std::pair{one, one}, std::pair{one, std::size_t{2}},
                                 std::pair{k, k}, std::pair{k, 2 * k}, std::pair{k, c.n}}) {
      probes.push_back({.query = q, .k = kk, .ef = ef});
    }
  }
  GraphParams params = vindex::test::graph_params(c);
  params.capacity = c.n + *rc::gen::inRange<std::size_t>(0, 70);  // spare capacity, as in Index
  const std::string err = compare_all_variants(params, c.data, probes);
  if (!err.empty()) {
    RC_FAIL(err);
  }
}

TEST(HnswVariants, IdenticalOnALargerRandomBuild) {
  // Beyond the property sizes: thousands of nodes (~32 bitset words) and several upper layers.
  // Kept small in dims and efC so the ASan build stays fast.
  constexpr std::size_t n = 2000;
  constexpr std::size_t dims = 8;
  std::mt19937 rng(2026);  // NOLINT(cert-msc32-c,cert-msc51-cpp): fixed seed on purpose
  std::normal_distribution<float> normal(0.0F, 1.0F);
  Matrix<float> data(n, dims);
  for (std::size_t i = 0; i < n; ++i) {
    for (float& x : data.row(i)) {
      x = normal(rng);
    }
  }
  std::vector<Probe> probes;
  for (int q = 0; q < 50; ++q) {
    std::vector<float> query(dims);
    for (float& x : query) {
      x = normal(rng);
    }
    probes.push_back({query, 10, 10});
    probes.push_back({query, 10, 50});
  }
  const GraphParams params{.capacity = n,
                           .m = 6,
                           .m0 = 12,
                           .ef_construction = 32,
                           .seed = 7,
                           .metric = Metric::l2,
                           .child_cap = 0};
  EXPECT_EQ(compare_all_variants(params, data, probes), "");
}

}  // namespace
