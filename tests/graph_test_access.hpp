#pragma once

// Test-only access to HnswGraph internals (it names this struct as a friend), to hand-build small
// graphs whose searches can be traced by hand.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "graph/hnsw.hpp"

namespace vindex::graph {

struct GraphTestAccess {
  struct Node {
    std::size_t level = 0;
    std::vector<std::vector<std::uint32_t>> lists;  // [layer], layers 0..level
  };

  /// Makes `g` hold exactly `nodes` (ids 0..n-1) with `entry` as the entry point. The ADR 0012
  /// tree is not set up: the result is for searching only.
  template <class G>
  static void hand_build(G& g, const std::vector<Node>& nodes, std::uint32_t entry) {
    for (std::uint32_t id = 0; id < nodes.size(); ++id) {
      const Node& n = nodes[id];
      g.links_.add_node(id, n.level);
      g.levels_[id] = static_cast<std::uint8_t>(n.level);
      for (std::size_t lc = 0; lc <= n.level; ++lc) {
        g.links_.replace_neighbors(id, lc, std::vector<std::uint32_t>(n.lists.at(lc)));
      }
    }
    g.size_ = nodes.size();
    g.entry_ = entry;
    g.top_ = nodes.at(entry).level;
  }
};

}  // namespace vindex::graph
