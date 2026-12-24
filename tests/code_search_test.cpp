// Searching a graph over int8 codes (ADR 0004): the same traversal as f32, on a graph built on
// f32.
#include <gtest/gtest.h>
// rapidcheck/gtest.h requires gtest.h first.
#include <rapidcheck/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <vector>

#include "distance/distance.hpp"
#include "graph/hnsw.hpp"
#include "hnsw_case.hpp"
#include "quant/scalar_quantizer.hpp"
#include "vindex/brute_force.hpp"

namespace {

using vindex::Matrix;
using vindex::Metric;
using vindex::graph::AllNeighborsPrefetch;
using vindex::graph::Candidate;
using vindex::graph::FlatLinkStore;
using vindex::graph::GenerationVisited;
using vindex::graph::GraphParams;
using vindex::graph::HnswGraph;
using vindex::graph::NextNeighborPrefetch;
using vindex::graph::SearchCounters;
using vindex::quant::ScalarQuantizer;
using Graph = HnswGraph<FlatLinkStore, GenerationVisited>;
using Codes = std::vector<std::int8_t>;

Matrix<std::int8_t> encode_rows(const ScalarQuantizer& quantizer, const Matrix<float>& rows) {
  Matrix<std::int8_t> codes(rows.rows(), rows.dims());
  for (std::size_t i = 0; i < rows.rows(); ++i) {
    quantizer.encode(rows.row(i), codes.row(i));
  }
  return codes;
}

template <class G>
G build(const GraphParams& params, const Matrix<float>& data) {
  G graph(params);
  for (std::uint32_t id = 0; id < data.rows(); ++id) {
    graph.insert(id, data);
  }
  return graph;
}

// With ef >= n every node is reached (ADR 0012), so the search is a sort of all code distances.
// The other prefetch policies and the counting search must agree with it.
RC_GTEST_PROP(CodeSearch, ExhaustiveEfEqualsBruteForceOverCodes, ()) {
  const vindex::test::Case c = vindex::test::gen_case();
  const GraphParams params = vindex::test::graph_params(c);
  const auto graph = build<Graph>(params, c.data);
  const auto next =
      build<HnswGraph<FlatLinkStore, GenerationVisited, NextNeighborPrefetch>>(params, c.data);
  const auto all =
      build<HnswGraph<FlatLinkStore, GenerationVisited, AllNeighborsPrefetch>>(params, c.data);
  const ScalarQuantizer quantizer = ScalarQuantizer::train(c.metric, c.data, c.n);
  const Matrix<std::int8_t> codes = encode_rows(quantizer, c.data);

  const auto row = *rc::gen::inRange<std::size_t>(0, c.n);
  Codes query(c.dims);
  quantizer.encode(c.data.row(row), query);

  std::vector<Candidate> expected;
  expected.reserve(c.n);
  for (std::uint32_t id = 0; id < c.n; ++id) {
    expected.emplace_back(vindex::distance::distance(c.metric, query, codes.row(id)), id);
  }
  std::ranges::sort(expected);

  RC_ASSERT(graph.search(query, c.n, c.n, codes) == expected);
  RC_ASSERT(next.search(query, c.n, c.n, codes) == expected);
  RC_ASSERT(all.search(query, c.n, c.n, codes) == expected);
  SearchCounters counters;
  RC_ASSERT(graph.search(query, c.n, c.n, codes, counters) == expected);
  RC_ASSERT(counters.visited == c.n);
}

TEST(CodeSearch, EmptyGraphFindsNothing) {
  const Graph graph(GraphParams{.capacity = 4});
  const Matrix<std::int8_t> codes(4, 3);
  EXPECT_TRUE(graph.search(Codes{1, 2, 3}, 2, 8, codes).empty());
}

// SIFT is integer-valued and easy to quantize, so inner product and cosine (no offset) are also
// checked on real-valued clustered data.
class CodeSearchReal : public testing::TestWithParam<Metric> {};

TEST_P(CodeSearchReal, ExactTopTenIsAmongTheTopFiftyCodes) {
  constexpr std::size_t n = 2000;
  constexpr std::size_t dims = 32;
  constexpr std::size_t n_queries = 100;
  constexpr std::size_t clusters = 20;
  const Metric metric = GetParam();
  std::mt19937 rng(7);  // NOLINT(cert-msc32-c,cert-msc51-cpp): fixed seed on purpose
  std::normal_distribution<float> gauss(0.0F, 1.0F);
  Matrix<float> centres(clusters, dims);
  for (std::size_t i = 0; i < clusters; ++i) {
    for (float& x : centres.row(i)) {
      x = 3.0F * gauss(rng);
    }
  }
  const auto sample = [&](std::size_t count) {
    Matrix<float> m(count, dims);
    for (std::size_t i = 0; i < count; ++i) {
      for (std::size_t j = 0; j < dims; ++j) {
        m.row(i)[j] = centres.row(i % clusters)[j] + gauss(rng);
      }
      if (metric == Metric::cosine) {
        vindex::distance::normalize(m.row(i));
      }
    }
    return m;
  };
  const Matrix<float> data = sample(n);
  const Matrix<float> queries = sample(n_queries);
  const auto graph = build<Graph>(GraphParams{.capacity = n, .metric = metric}, data);
  const ScalarQuantizer quantizer = ScalarQuantizer::train(metric, data, n);
  const Matrix<std::int8_t> codes = encode_rows(quantizer, data);
  const auto truth = vindex::brute_force_knn(data, queries, 10, metric);

  std::size_t found = 0;
  Codes query(dims);
  for (std::size_t q = 0; q < n_queries; ++q) {
    quantizer.encode(queries.row(q), query);
    const auto top = graph.search(query, 50, 200, codes);
    for (const std::uint32_t id : truth.ids.row(q)) {
      found += std::ranges::find(top, id, &Candidate::second) != top.end() ? 1U : 0U;
    }
  }
  EXPECT_GE(static_cast<double>(found) / (n_queries * 10.0), 0.99);
}

INSTANTIATE_TEST_SUITE_P(RealData, CodeSearchReal,
                         testing::Values(Metric::inner_product, Metric::cosine),
                         [](const auto& test) {
                           return std::string(vindex::to_string(test.param));
                         });

}  // namespace
