#pragma once

// Random HNSW build cases for RapidCheck properties (hnsw_property_test, hnsw_variants_test).
// Sizes: n 1..200, dims 1..32, M 2..16, child cap 1..M0-1, ef_construction 1..64, every metric.
// Values come from a tiny integer range part of the time, so duplicates and distance ties (the
// hard cases for pruning and reachability) are common. Call gen_case() inside a property.

#include <rapidcheck.h>

#include <cstddef>
#include <cstdint>
#include <vector>

#include "distance/distance.hpp"
#include "graph/hnsw.hpp"
#include "vindex/matrix.hpp"
#include "vindex/metric.hpp"

namespace vindex::test {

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

inline Case gen_case() {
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

inline graph::GraphParams graph_params(const Case& c) {
  return {.capacity = c.n,
          .m = c.m,
          .m0 = 2 * c.m,
          .ef_construction = c.ef_construction,
          .seed = c.seed,
          .metric = c.metric,
          .child_cap = c.child_cap};
}

}  // namespace vindex::test
