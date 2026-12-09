// ADR 0001: every (link store, visited set) combination must be an exact equivalent of the
// default. Same inputs, same seed -> same levels, same tree, same neighbour lists in the same
// order, and bit-identical search results at every ef. M4 then measures only their cost.
#include <gtest/gtest.h>
// rapidcheck/gtest.h requires gtest.h first.
#include <rapidcheck/gtest.h>

#include <cstddef>
#include <cstdint>
#include <format>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "distance/distance.hpp"
#include "graph/hnsw.hpp"
#include "graph_invariants.hpp"
#include "hnsw_case.hpp"

namespace {

using vindex::Matrix;
using vindex::Metric;
using vindex::graph::BitsetVisited;
using vindex::graph::FlatLinkStore;
using vindex::graph::GenerationVisited;
using vindex::graph::GraphParams;
using vindex::graph::HnswGraph;
using vindex::graph::NestedLinkStore;
using vindex::graph::UnorderedSetVisited;
using Reference = HnswGraph<FlatLinkStore, GenerationVisited>;

struct Probe {
  std::vector<float> query;
  std::size_t k = 0;
  std::size_t ef = 0;
};

template <class G>
G build(const GraphParams& p, const Matrix<float>& data) {
  G g(p);
  for (std::uint32_t id = 0; id < data.rows(); ++id) {
    g.insert(id, data);
  }
  return g;
}

// First difference between `ref` and `g` (structure, then searches), or "" if identical.
template <class G>
std::string compare(const Reference& ref, const G& g, const Matrix<float>& data,
                    const std::vector<Probe>& probes) {
  if (const std::string err = vindex::test::check_invariants(g); !err.empty()) {
    return "invariants: " + err;
  }
  if (g.size() != ref.size() || g.entry_point() != ref.entry_point() ||
      g.top_level() != ref.top_level()) {
    return "size, entry point or top level differ";
  }
  for (std::uint32_t id = 0; id < ref.size(); ++id) {
    if (g.level(id) != ref.level(id) || g.parent(id) != ref.parent(id)) {
      return std::format("node {}: level or parent differs", id);
    }
    for (std::size_t lc = 0; lc <= ref.level(id); ++lc) {
      if (!std::ranges::equal(g.neighbors(id, lc), ref.neighbors(id, lc))) {
        return std::format("node {} layer {}: neighbour lists differ", id, lc);
      }
    }
  }
  for (const Probe& p : probes) {
    if (g.search(p.query, p.k, p.ef, data) != ref.search(p.query, p.k, p.ef, data)) {
      return std::format("search k={} ef={} differs", p.k, p.ef);
    }
  }
  return {};
}

// Runs compare() for the five non-default combinations; returns the first failure, or "".
std::string compare_all_variants(const GraphParams& params, const Matrix<float>& data,
                                 const std::vector<Probe>& probes) {
  const auto ref = build<Reference>(params, data);
  std::string err;
  auto check = [&]<class L, class V>(const char* name) {
    if (err.empty()) {
      const std::string e = compare(ref, build<HnswGraph<L, V>>(params, data), data, probes);
      if (!e.empty()) {
        err = std::format("{}: {}", name, e);
      }
    }
  };
  check.template operator()<FlatLinkStore, BitsetVisited>("Flat+Bitset");
  check.template operator()<FlatLinkStore, UnorderedSetVisited>("Flat+UnorderedSet");
  check.template operator()<NestedLinkStore, GenerationVisited>("Nested+Generation");
  check.template operator()<NestedLinkStore, BitsetVisited>("Nested+Bitset");
  check.template operator()<NestedLinkStore, UnorderedSetVisited>("Nested+UnorderedSet");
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
    for (const std::size_t ef : {std::size_t{1}, k, 2 * k, c.n}) {  // small ef: order matters
      probes.push_back({q, k, ef});
    }
  }
  const std::string err = compare_all_variants(vindex::test::graph_params(c), c.data, probes);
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
