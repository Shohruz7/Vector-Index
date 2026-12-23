#pragma once

// Structural invariants of an HNSW graph (M2 acceptance criteria, ADR 0012). Returns an empty
// string when every invariant holds, otherwise a description of the first violation.

#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <vector>

#include "graph/hnsw.hpp"

namespace vindex::test {

// Nodes reachable from `start` on layer 0, following links forward or (reverse) backward.
template <class Graph>
std::size_t reachable_layer0(const Graph& g, std::uint32_t start, bool reverse) {
  const auto n = static_cast<std::uint32_t>(g.ids_end());
  std::vector<std::vector<std::uint32_t>> adj(n);
  for (std::uint32_t a = 0; a < n; ++a) {
    if (!g.linked(a)) {
      continue;
    }
    for (const std::uint32_t b : g.neighbors(a, 0)) {
      if (reverse) {
        adj[b].push_back(a);
      } else {
        adj[a].push_back(b);
      }
    }
  }
  std::vector<bool> seen(n, false);
  std::vector<std::uint32_t> stack{start};
  seen[start] = true;
  std::size_t count = 1;
  while (!stack.empty()) {
    const std::uint32_t x = stack.back();
    stack.pop_back();
    for (const std::uint32_t y : adj[x]) {
      if (!seen[y]) {
        seen[y] = true;
        ++count;
        stack.push_back(y);
      }
    }
  }
  return count;
}

/// After a parallel build a parent may have a larger id than its child, because ids are handed out
/// before nodes become visible.
template <class Graph>
std::string check_invariants(const Graph& g, bool parallel_build = false) {
  const auto n = static_cast<std::uint32_t>(g.ids_end());
  if (n == 0) {
    return {};
  }
  std::size_t max_level = 0;
  std::vector<std::uint32_t> child_count(n, 0);
  std::size_t linked = 0;
  for (std::uint32_t id = 0; id < n; ++id) {
    if (!g.linked(id)) {  // its insert failed
      continue;
    }
    ++linked;
    max_level = std::max(max_level, g.level(id));
    for (std::size_t lc = 0; lc <= g.level(id); ++lc) {
      const auto list = g.neighbors(id, lc);
      if (list.size() > g.max_degree(lc)) {
        return std::format("node {} layer {}: degree {} > max {}", id, lc, list.size(),
                           g.max_degree(lc));
      }
      std::vector<bool> dup(n, false);
      for (const std::uint32_t nb : list) {
        if (nb == id) {
          return std::format("node {} layer {}: self-link", id, lc);
        }
        if (nb >= n || !g.linked(nb)) {
          return std::format("node {} layer {}: link to missing node {}", id, lc, nb);
        }
        if (g.level(nb) < lc) {
          return std::format("node {} layer {}: link to {} which has level {}", id, lc, nb,
                             g.level(nb));
        }
        if (dup[nb]) {
          return std::format("node {} layer {}: duplicate link to {}", id, lc, nb);
        }
        dup[nb] = true;
      }
    }
    // ADR 0012 spanning tree: node 0 (first inserted) is the root; every other node has an
    // earlier parent (so the parent graph is acyclic: a tree) and both tree links exist.
    const std::uint32_t p = g.parent(id);
    if (id == 0) {
      if (p != graph::no_parent) {
        return std::format("root 0 has parent {}", p);
      }
      continue;
    }
    if (p >= n || (!parallel_build && p >= id)) {
      return std::format("node {}: parent {} is not an earlier node", id, p);
    }
    ++child_count[p];
    const auto has = [&](std::uint32_t a, std::uint32_t b) {
      const auto l = g.neighbors(a, 0);
      return std::ranges::find(l, b) != l.end();
    };
    if (!has(id, p)) {
      return std::format("node {}: missing tree link to parent {}", id, p);
    }
    if (!has(p, id)) {
      return std::format("node {}: parent {} lost the tree link back", id, p);
    }
  }
  if (linked != g.size()) {
    return std::format("{} nodes linked but size {}", linked, g.size());
  }
  for (std::uint32_t id = 0; id < n; ++id) {
    if (!g.linked(id)) {
      continue;
    }
    if (child_count[id] != g.children(id)) {
      return std::format("node {}: children counter {} but {} actual", id, g.children(id),
                         child_count[id]);
    }
    if (g.children(id) > g.child_cap()) {
      return std::format("node {}: {} children > cap {}", id, g.children(id), g.child_cap());
    }
  }
  if (g.top_level() != max_level || g.level(g.entry_point()) != max_level) {
    return std::format("entry point {} (level {}) / top level {} but max level {}", g.entry_point(),
                       g.level(g.entry_point()), g.top_level(), max_level);
  }
  const std::size_t fwd = reachable_layer0(g, g.entry_point(), false);
  const std::size_t bwd = reachable_layer0(g, g.entry_point(), true);
  if (fwd != linked || bwd != linked) {
    return std::format(
        "layer 0 not strongly connected: {} of {} reachable from the entry point, "
        "{} reach it",
        fwd, linked, bwd);
  }
  return {};
}

}  // namespace vindex::test
