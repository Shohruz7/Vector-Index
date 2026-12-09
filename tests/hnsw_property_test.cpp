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
#include "index_internal.hpp"
#include "vindex/index.hpp"

namespace {

using vindex::Index;
using vindex::IndexInternals;
using vindex::IndexParams;
using vindex::Matrix;
using vindex::Metric;
using vindex::graph::GraphParams;
using Graph =
    vindex::graph::HnswGraph<vindex::graph::FlatLinkStore, vindex::graph::GenerationVisited>;

struct Case {
  std::size_t n = 0;
  std::size_t dims = 0;
  std::size_t m = 0;
  std::size_t child_cap = 0;
  std::size_t ef_construction = 0;
  Metric metric = Metric::l2;
  std::uint64_t seed = 0;
  Matrix<float> data;  // n x dims, normalised for cosine
};

Case gen_case() {
  Case c;
  c.n = *rc::gen::inRange<std::size_t>(1, 201);
  c.dims = *rc::gen::inRange<std::size_t>(1, 33);
  c.m = *rc::gen::inRange<std::size_t>(2, 17);
  c.child_cap = *rc::gen::inRange<std::size_t>(1, 2 * c.m);  // [1, M0 - 1]
  c.ef_construction = *rc::gen::inRange<std::size_t>(1, 65);
  c.metric = *rc::gen::element(Metric::l2, Metric::inner_product, Metric::cosine);
  c.seed = *rc::gen::arbitrary<std::uint64_t>();
  const int spread = *rc::gen::element(1, 3, 1000);  // 1 or 3: many duplicates and ties
  const auto values =
      *rc::gen::container<std::vector<int>>(c.n * c.dims, rc::gen::inRange(-spread, spread + 1));
  c.data = Matrix<float>(c.n, c.dims);
  for (std::size_t i = 0; i < c.n; ++i) {
    for (std::size_t j = 0; j < c.dims; ++j) {
      c.data.row(i)[j] = static_cast<float>(values[(i * c.dims) + j]);
    }
    if (c.metric == Metric::cosine) {
      vindex::distance::normalize(c.data.row(i));
    }
  }
  return c;
}

GraphParams graph_params(const Case& c) {
  return {.capacity = c.n,
          .m = c.m,
          .m0 = 2 * c.m,
          .ef_construction = c.ef_construction,
          .seed = c.seed,
          .metric = c.metric,
          .child_cap = c.child_cap};
}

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
