// Property tests for the HNSW graph (M2 acceptance criteria):
//  - structural invariants and strong connectivity of layer 0 (ADR 0012) after every insert;
//  - exhaustive search (ef >= size) equals brute force, for every metric;
//  - the same seed and inputs build the same graph.
// Sizes: n 1..200, dims 1..32, M 2..16, child cap 1..M0-1, ef_construction 1..64.
// Values come from a small integer range part of the time, so duplicates and distance ties
// (the hard cases for pruning and reachability) are common.
#include <gtest/gtest.h>
// rapidcheck/gtest.h requires gtest.h first.
#include <rapidcheck/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "distance/distance.hpp"
#include "graph/hnsw.hpp"
#include "graph_invariants.hpp"
#include "hnsw_case.hpp"
#include "index_internal.hpp"
#include "vindex/index.hpp"

namespace {

using vindex::Index;
using vindex::IndexInternals;
using vindex::IndexParams;
using vindex::Matrix;
using vindex::Metric;
using Graph =
    vindex::graph::HnswGraph<vindex::graph::FlatLinkStore, vindex::graph::GenerationVisited>;

using vindex::test::Case;
using vindex::test::gen_case;
using vindex::test::graph_params;

RC_GTEST_PROP(HnswProperty, InvariantsHoldAfterEveryInsert, ()) {
  const Case c = gen_case();
  Graph g(graph_params(c));
  for (std::uint32_t id = 0; id < c.n; ++id) {
    g.insert(id, c.data);
    const std::string err = vindex::test::check_invariants(g);
    if (!err.empty()) {
      RC_FAIL(std::format("after inserting node {}: {}", id, err));
    }
  }
}

RC_GTEST_PROP(HnswProperty, ParallelBuildsKeepInvariantsAndEveryVector, ()) {
  const Case c = gen_case();
  const auto threads = *rc::gen::inRange<std::size_t>(2, 9);
  Index idx(IndexParams{.dims = c.dims,
                        .metric = c.metric,
                        .m = c.m,
                        .ef_construction = c.ef_construction,
                        .capacity = c.n,
                        .seed = c.seed});
  idx.add_batch(c.data, threads);
  RC_ASSERT(vindex::test::check_invariants(IndexInternals::graph(idx), true) == "");
  RC_ASSERT(idx.search(c.data.row(0), c.n, c.n).size() == c.n);
}

RC_GTEST_PROP(HnswProperty, ExhaustiveSearchEqualsBruteForce, ()) {
  const Case c = gen_case();
  Index idx(IndexParams{.dims = c.dims,
                        .metric = c.metric,
                        .m = c.m,
                        .ef_construction = c.ef_construction,
                        .capacity = c.n,
                        .seed = c.seed});
  for (std::size_t i = 0; i < c.n; ++i) {
    idx.add(c.data.row(i), 1000 + i);
  }
  const std::size_t k = *rc::gen::inRange<std::size_t>(1, c.n + 3);
  // Queries: some stored vectors, plus random points from the same range.
  const auto extra = *rc::gen::container<std::vector<int>>(c.dims, rc::gen::inRange(-3, 4));
  const std::vector<std::vector<float>> queries{
      std::vector<float>(c.data.row(0).begin(), c.data.row(0).end()),
      std::vector<float>(c.data.row(c.n - 1).begin(), c.data.row(c.n - 1).end()),
      std::vector<float>(extra.begin(), extra.end())};

  // Oracle: the same kernel over the vectors as stored (normalised for cosine), ordered by
  // (distance, id), so the comparison can be exact.
  const Matrix<float>& stored = IndexInternals::vectors(idx);
  for (auto q : queries) {
    const std::vector<vindex::Neighbor> got = idx.search(q, k, c.n);
    if (c.metric == Metric::cosine) {
      vindex::distance::normalize(q);
    }
    std::vector<std::pair<float, std::uint32_t>> all;
    all.reserve(c.n);
    for (std::uint32_t id = 0; id < c.n; ++id) {
      all.emplace_back(vindex::distance::distance(c.metric, q, stored.row(id)), id);
    }
    std::ranges::sort(all);
    RC_ASSERT(got.size() == std::min(k, c.n));
    for (std::size_t i = 0; i < got.size(); ++i) {
      RC_ASSERT(got[i].label == 1000 + all[i].second);
      RC_ASSERT(got[i].distance == all[i].first);
    }
  }
}

// M4: search_with_stats returns exactly what search returns (labels and distances), and its
// counters are consistent: every result was visited, every visited node had its distance computed,
// and there is one hop count per layer.
RC_GTEST_PROP(HnswProperty, SearchWithStatsEqualsSearch, ()) {
  const Case c = gen_case();
  Index idx(IndexParams{.dims = c.dims,
                        .metric = c.metric,
                        .m = c.m,
                        .ef_construction = c.ef_construction,
                        .capacity = c.n,
                        .seed = c.seed});
  for (std::size_t i = 0; i < c.n; ++i) {
    idx.add(c.data.row(i), 1000 + i);
  }
  const std::size_t k = *rc::gen::inRange<std::size_t>(1, c.n + 3);
  const auto extra = *rc::gen::container<std::vector<int>>(c.dims, rc::gen::inRange(-3, 4));
  const std::vector<std::vector<float>> queries{
      std::vector<float>(c.data.row(0).begin(), c.data.row(0).end()),
      std::vector<float>(extra.begin(), extra.end())};
  for (const auto& q : queries) {
    for (const std::size_t ef : {std::size_t{1}, k, c.n}) {
      const std::vector<vindex::Neighbor> plain = idx.search(q, k, ef);
      const vindex::SearchWithStats counted = idx.search_with_stats(q, k, ef);
      RC_ASSERT(counted.neighbors.size() == plain.size());
      for (std::size_t i = 0; i < plain.size(); ++i) {
        RC_ASSERT(counted.neighbors[i].label == plain[i].label);
        RC_ASSERT(counted.neighbors[i].distance == plain[i].distance);
      }
      const vindex::SearchStats& st = counted.stats;
      RC_ASSERT(st.hops_per_layer.size() == idx.stats().top_level + 1);
      RC_ASSERT(st.visited >= plain.size());
      RC_ASSERT(st.distance_computations >= st.visited);
      RC_ASSERT(st.hops_per_layer.at(0) >= 1U);
    }
  }
}

RC_GTEST_PROP(HnswProperty, SameSeedBuildsSameGraph, ()) {
  const Case c = gen_case();
  Graph a(graph_params(c));
  Graph b(graph_params(c));
  for (std::uint32_t id = 0; id < c.n; ++id) {
    a.insert(id, c.data);
    b.insert(id, c.data);
  }
  RC_ASSERT(a.entry_point() == b.entry_point());
  RC_ASSERT(a.top_level() == b.top_level());
  for (std::uint32_t id = 0; id < c.n; ++id) {
    RC_ASSERT(a.level(id) == b.level(id));
    RC_ASSERT(a.parent(id) == b.parent(id));
    for (std::size_t lc = 0; lc <= a.level(id); ++lc) {
      const auto la = a.neighbors(id, lc);
      const auto lb = b.neighbors(id, lc);
      RC_ASSERT(std::ranges::equal(la, lb));
    }
  }
}

}  // namespace
