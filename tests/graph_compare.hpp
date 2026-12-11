#pragma once

// Helpers to check that two HnswGraph instantiations (different link stores / visited sets /
// prefetch) built the same graph and answer searches the same way (ADR 0001 equivalence), and that
// the counting search returns exactly what the plain search returns (M4).

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <vector>

#include "graph/hnsw.hpp"
#include "graph_invariants.hpp"
#include "vindex/matrix.hpp"

namespace vindex::test {

struct Probe {
  std::vector<float> query;
  std::size_t k = 0;
  std::size_t ef = 0;
};

template <class G>
G build_graph(const graph::GraphParams& p, const Matrix<float>& data) {
  G g(p);
  for (std::uint32_t id = 0; id < data.rows(); ++id) {
    g.insert(id, data);
  }
  return g;
}

/// First difference between graphs a and b, or "" if they are identical: invariants of b, then
/// size, entry point, top level, fallback count, every level, parent and neighbour list (in
/// order), then the results of every probe (ids and distances compared with ==). For each probe,
/// both graphs' counting searches must also return the plain result, with equal counters (the
/// variants do the same work; they only store it differently).
template <class A, class B>
std::string graph_diff(const A& a, const B& b, const Matrix<float>& data,
                       const std::vector<Probe>& probes) {
  if (const std::string err = check_invariants(b); !err.empty()) {
    return "invariants: " + err;
  }
  if (b.size() != a.size() || b.entry_point() != a.entry_point() ||
      b.top_level() != a.top_level() || b.parent_fallbacks() != a.parent_fallbacks()) {
    return "size, entry point, top level or fallback count differ";
  }
  for (std::uint32_t id = 0; id < a.size(); ++id) {
    if (b.level(id) != a.level(id) || b.parent(id) != a.parent(id)) {
      return std::format("node {}: level or parent differs", id);
    }
    for (std::size_t lc = 0; lc <= a.level(id); ++lc) {
      if (!std::ranges::equal(b.neighbors(id, lc), a.neighbors(id, lc))) {
        return std::format("node {} layer {}: neighbour lists differ", id, lc);
      }
    }
  }
  for (const Probe& p : probes) {
    const auto plain = a.search(p.query, p.k, p.ef, data);
    if (b.search(p.query, p.k, p.ef, data) != plain) {
      return std::format("search k={} ef={} differs", p.k, p.ef);
    }
    graph::SearchCounters ca;
    graph::SearchCounters cb;
    if (a.search(p.query, p.k, p.ef, data, ca) != plain ||
        b.search(p.query, p.k, p.ef, data, cb) != plain) {
      return std::format("counting search k={} ef={} differs from plain search", p.k, p.ef);
    }
    if (ca.distance_computations != cb.distance_computations || ca.visited != cb.visited ||
        ca.hops_per_layer != cb.hops_per_layer) {
      return std::format("counters k={} ef={} differ", p.k, p.ef);
    }
  }
  return {};
}

}  // namespace vindex::test
