#pragma once

// HNSW graph (SPEC §4, Malkov & Yashunin Algorithms 1-4). Any number of searches may run at once,
// but not during an insert (M6 lifts this, ADR 0003). Project rules:
//  - ADR 0001: the link store and visited set are policies (src/graph/policies.hpp); the defaults
//    are a flat layer 0 and a generation-stamped array, the simple variants serve M4's ablations.
//    M4 adds a third policy, software prefetch in search_layer (default: none).
//  - Per-search counters (M4) are a template parameter of search(), not of the graph: the
//    three-argument search() uses NoStats and so contains no counting code.
//  - ADR 0012: layer 0 keeps a protected bidirectional spanning tree, so it is strongly connected
//    after every insert and no node can become unreachable.
//
// The graph does not own vectors: every call takes the Matrix that holds them (row id = node id).
// Candidates are (distance, id) pairs compared lexicographically everywhere, so ties are
// deterministic and a search with ef >= size() is exactly brute force.

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <queue>
#include <span>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <vector>

#include "distance/distance.hpp"
#include "graph/level.hpp"
#include "graph/link_store.hpp"
#include "graph/policies.hpp"
#include "graph/visited.hpp"
#include "scratch_pool.hpp"
#include "vindex/matrix.hpp"
#include "vindex/metric.hpp"

namespace vindex::graph {

/// (distance, id); lexicographic order = closer first, then smaller id.
using Candidate = std::pair<float, std::uint32_t>;

inline constexpr std::uint32_t no_parent = std::numeric_limits<std::uint32_t>::max();

struct GraphParams {
  std::size_t capacity = 0;
  std::size_t m = 16;   // max links per node on layers > 0
  std::size_t m0 = 32;  // max links per node on layer 0 (2M)
  std::size_t ef_construction = 200;
  std::uint64_t seed = 100;
  Metric metric = Metric::l2;
  std::size_t child_cap = 0;  // ADR 0012 tree: max children per node; 0 = M0 / 2 (test hook)
};

/// Algorithm 4 (heuristic), without extendCandidates / keepPrunedConnections (hnswlib default).
///
/// `candidates` must be sorted ascending by distance to the base point. Entries of `protect`
/// (which must also appear in `candidates`) are kept unconditionally and first (ADR 0012); the
/// remaining slots go to candidates that are closer to the base point than to every entry already
/// kept. As in hnswlib, if there are no more candidates than `max`, all are kept.
/// `dist(a, b)` returns the distance between nodes a and b.
template <class Dist>
std::vector<std::uint32_t> select_neighbors(std::span<const Candidate> candidates, std::size_t max,
                                            std::span<const std::uint32_t> protect,
                                            const Dist& dist) {
  std::vector<std::uint32_t> out(protect.begin(), protect.end());
  if (candidates.size() <= max) {
    for (const auto& [d, id] : candidates) {
      if (std::ranges::find(protect, id) == protect.end()) {
        out.push_back(id);
      }
    }
    return out;
  }
  for (const auto& [d, id] : candidates) {
    if (out.size() >= max) {
      break;
    }
    if (std::ranges::find(protect, id) != protect.end()) {
      continue;
    }
    bool diverse = true;
    for (const std::uint32_t kept : out) {
      if (dist(id, kept) < d) {  // id is closer to an already-kept node than to the base
        diverse = false;
        break;
      }
    }
    if (diverse) {
      out.push_back(id);
    }
  }
  return out;
}

template <LinkStore Links, VisitedSet Visited, PrefetchPolicy Prefetch = NoPrefetch>
class HnswGraph {
 public:
  explicit HnswGraph(const GraphParams& p)
      : params_(p),
        child_cap_(p.child_cap != 0 ? p.child_cap : p.m0 / 2),
        level_gen_(p.seed, 1.0 / std::log(static_cast<double>(p.m))),
        links_(p.capacity, p.m, p.m0),
        visited_pool_(p.capacity),
        levels_(p.capacity, 0),
        parent_(p.capacity, no_parent),
        children_(p.capacity, 0) {
    assert(p.m >= 2 && p.m0 >= p.m && child_cap_ >= 1 && child_cap_ + 1 <= p.m0);
  }

  /// Inserts node `id` (must equal size()) whose vector is vectors.row(id).
  ///
  /// Two phases, so a throw (e.g. std::bad_alloc) leaves the graph unchanged and usable:
  ///  1. prepare: every search, selection and pruned list is computed into locals;
  ///  2. commit: noexcept writes only (moved lists, counters).
  /// A failed insert still consumes one level draw, so a retried build differs from an
  /// uninterrupted one with the same seed.
  void insert(std::uint32_t id, const Matrix<float>& vectors) {
    assert(id == size_ && id < params_.capacity);
    const std::size_t level = std::min<std::size_t>(level_gen_.next(), max_level);
    links_.add_node(id, level);  // id is not reachable until commit, so this is not visible
    if (id == 0) {               // first node: entry point and root of the spanning tree
      levels_[0] = static_cast<std::uint8_t>(level);
      entry_ = 0;
      top_ = level;
      size_ = 1;
      return;
    }

    // ---- phase 1: prepare ----
    const std::span<const float> q = vectors.row(id);
    NoStats none;
    Candidate ep{dist_to(q, entry_, vectors), entry_};
    for (std::size_t lc = top_; lc > level; --lc) {
      ep = greedy(q, ep, lc, vectors, none);
    }
    std::uint32_t parent = no_parent;
    bool fallback = false;
    std::vector<ListUpdate> updates;
    std::vector<Candidate> eps{ep};
    for (std::size_t lc = std::min(level, top_) + 1; lc-- > 0;) {
      std::vector<Candidate> w = search_layer(q, eps, params_.ef_construction, lc, vectors, none);
      std::vector<std::uint32_t> selected =
          select_neighbors(std::span<const Candidate>(w), params_.m, {}, node_dist(vectors));
      if (lc == 0) {
        std::tie(parent, fallback) = choose_parent(q, id, w, vectors);
        if (std::ranges::find(selected, parent) == selected.end()) {
          selected.push_back(parent);  // tree edge id -> parent (M + 1 <= M0 entries)
        }
      }
      updates.reserve(updates.size() + 1 + selected.size());
      for (const std::uint32_t n : selected) {
        updates.push_back({n, lc, linked_list(n, id, parent, lc, vectors)});
      }
      updates.push_back({id, lc, std::move(selected)});
      eps = std::move(w);
    }

    // ---- phase 2: commit (noexcept) ----
    levels_[id] = static_cast<std::uint8_t>(level);
    parent_[id] = parent;
    ++children_[parent];
    parent_fallbacks_ += fallback ? 1 : 0;
    for (ListUpdate& u : updates) {
      links_.replace_neighbors(u.node, u.level, std::move(u.list));
    }
    size_ = id + std::size_t{1};
    if (level > top_) {
      top_ = level;
      entry_ = id;
    }
  }

  /// What the plain search() counts with: nothing (tests assert this stays NoStats).
  using PlainStats = NoStats;

  /// The k nearest nodes to q (ascending (distance, id)), searching layer 0 with max(ef, k).
  [[nodiscard]] std::vector<Candidate> search(std::span<const float> q, std::size_t k,
                                              std::size_t ef, const Matrix<float>& vectors) const {
    PlainStats none;
    return search(q, k, ef, vectors, none);
  }

  /// The same search, reporting its work to `stats` (begin(top_level() + 1) is called first, even
  /// on an empty graph). Results are identical to the three-argument search() for every Stats.
  template <SearchStatsPolicy Stats>
  [[nodiscard]] std::vector<Candidate> search(std::span<const float> q, std::size_t k,
                                              std::size_t ef, const Matrix<float>& vectors,
                                              Stats& stats) const {
    stats.begin(top_ + 1);
    if (size_ == 0) {
      return {};
    }
    stats.distance();
    Candidate ep{dist_to(q, entry_, vectors), entry_};
    for (std::size_t lc = top_; lc > 0; --lc) {
      ep = greedy(q, ep, lc, vectors, stats);
    }
    const std::array<Candidate, 1> start{ep};
    std::vector<Candidate> w = search_layer(q, start, std::max(ef, k), 0, vectors, stats);
    if (w.size() > k) {
      w.resize(k);
    }
    return w;
  }

  // ---- read-only inspection (tests, stats) ----
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] std::uint32_t entry_point() const noexcept { return entry_; }
  [[nodiscard]] std::size_t top_level() const noexcept { return top_; }
  [[nodiscard]] std::size_t level(std::uint32_t id) const { return levels_.at(id); }
  [[nodiscard]] std::span<const std::uint32_t> neighbors(std::uint32_t id, std::size_t lc) const {
    return links_.neighbors(id, lc);
  }
  [[nodiscard]] std::size_t max_degree(std::size_t lc) const { return links_.max_degree(lc); }
  [[nodiscard]] std::uint32_t parent(std::uint32_t id) const { return parent_.at(id); }
  [[nodiscard]] std::uint32_t children(std::uint32_t id) const { return children_.at(id); }
  [[nodiscard]] std::size_t child_cap() const noexcept { return child_cap_; }
  /// Inserts whose parent came from the full-scan fallback (ADR 0012), not from the candidates.
  [[nodiscard]] std::size_t parent_fallbacks() const noexcept { return parent_fallbacks_; }
  /// Heap bytes held by the neighbour lists (LinkStore::memory_bytes). O(size()).
  [[nodiscard]] std::size_t links_bytes() const noexcept { return links_.memory_bytes(); }

  /// Levels are stored as uint8. Unreachable in practice: U has 53 bits, so the largest level
  /// the generator can return is floor(53 ln 2 / ln M) <= 53 (for M >= 2).
  static constexpr std::size_t max_level = 255;

 private:
  [[nodiscard]] float dist_to(std::span<const float> q, std::uint32_t id,
                              const Matrix<float>& vectors) const {
    return distance::distance(params_.metric, q, vectors.row(id));
  }

  [[nodiscard]] auto node_dist(const Matrix<float>& vectors) const {
    return [this, &vectors](std::uint32_t a, std::uint32_t b) {
      return distance::distance(params_.metric, vectors.row(a), vectors.row(b));
    };
  }

  // Greedy descent on one upper layer (ef = 1). Strictly decreasing (distance, id): terminates.
  template <SearchStatsPolicy Stats>
  [[nodiscard]] Candidate greedy(std::span<const float> q, Candidate ep, std::size_t lc,
                                 const Matrix<float>& vectors, Stats& stats) const {
    bool changed = true;
    while (changed) {
      changed = false;
      stats.hop(lc);
      for (const std::uint32_t e : links_.neighbors(ep.second, lc)) {
        stats.distance();
        const Candidate c{dist_to(q, e, vectors), e};
        if (c < ep) {
          ep = c;
          changed = true;
        }
      }
    }
    return ep;
  }

  // SEARCH-LAYER: candidate min-heap + result max-heap bounded by ef. Stops when the closest
  // candidate is farther than the farthest result and the result is full (hnswlib's rule), so
  // with ef >= size() it explores every node reachable on this layer. Returns ascending order.
  template <SearchStatsPolicy Stats>
  [[nodiscard]] std::vector<Candidate> search_layer(std::span<const float> q,
                                                    std::span<const Candidate> eps, std::size_t ef,
                                                    std::size_t lc, const Matrix<float>& vectors,
                                                    Stats& stats) const {
    const auto lease = visited_pool_.borrow();
    Visited& visited = *lease;
    visited.reset();
    std::priority_queue<Candidate, std::vector<Candidate>, std::greater<>> candidates;
    std::priority_queue<Candidate> results;
    for (const Candidate& e : eps) {
      if (visited.insert(e.second)) {
        stats.visit();
        candidates.push(e);
        results.push(e);
        if (results.size() > ef) {
          results.pop();
        }
      }
    }
    while (!candidates.empty()) {
      const Candidate c = candidates.top();
      if (results.size() >= ef && c.first > results.top().first) {
        break;
      }
      candidates.pop();
      stats.hop(lc);
      const std::span<const std::uint32_t> list = links_.neighbors(c.second, lc);
      Prefetch::before_scan(list, vectors);
      for (std::size_t i = 0; i < list.size(); ++i) {
        Prefetch::before_visit(list, i, vectors);
        const std::uint32_t e = list[i];
        if (!visited.insert(e)) {
          continue;
        }
        stats.visit();
        stats.distance();
        const Candidate ce{dist_to(q, e, vectors), e};
        if (results.size() < ef || ce < results.top()) {
          candidates.push(ce);
          results.push(ce);
          if (results.size() > ef) {
            results.pop();
          }
        }
      }
    }
    std::vector<Candidate> out(results.size());
    for (std::size_t i = out.size(); i-- > 0;) {
      out[i] = results.top();
      results.pop();
    }
    return out;
  }

  // ADR 0012: the parent is the closest candidate below the child cap; if every candidate is at
  // the cap, the nearest such node overall (returned with fallback = true). One always exists:
  // id - 1 tree edges among id nodes put at most (id - 1) / cap < id nodes at the cap.
  // The scan starts from a real node, so even incomparable (NaN) distances cannot yield the
  // sentinel; the throw guards the counting argument itself.
  [[nodiscard]] std::pair<std::uint32_t, bool> choose_parent(std::span<const float> q,
                                                             std::uint32_t id,
                                                             std::span<const Candidate> w,
                                                             const Matrix<float>& vectors) const {
    for (const auto& [d, x] : w) {
      if (children_[x] < child_cap_) {
        return {x, false};
      }
    }
    std::uint32_t best = no_parent;
    float best_d = 0.0F;
    for (std::uint32_t x = 0; x < id; ++x) {
      if (children_[x] >= child_cap_) {
        continue;
      }
      const float d = dist_to(q, x, vectors);
      if (best == no_parent || d < best_d) {
        best = x;
        best_d = d;
      }
    }
    if (best == no_parent) {
      throw std::logic_error("HnswGraph: no node below the child cap (ADR 0012 invariant broken)");
    }
    return {best, true};
  }

  struct ListUpdate {
    std::uint32_t node = 0;
    std::size_t level = 0;
    std::vector<std::uint32_t> list;
  };

  // ADR 0012 tree: edge a -> b is protected iff b's parent is a or a's parent is b. `id` is the
  // node being inserted, whose parent (`id_parent`) is not committed yet.
  [[nodiscard]] bool is_protected(std::uint32_t a, std::uint32_t b, std::uint32_t id,
                                  std::uint32_t id_parent) const {
    const std::uint32_t pa = a == id ? id_parent : parent_[a];
    const std::uint32_t pb = b == id ? id_parent : parent_[b];
    return pb == a || pa == b;
  }

  // n's list on layer lc with the link n -> id added, shrunk with the heuristic if it overflows.
  // On layer 0, n's tree edges (to its parent and to its children) are kept first.
  [[nodiscard]] std::vector<std::uint32_t> linked_list(std::uint32_t n, std::uint32_t id,
                                                       std::uint32_t id_parent, std::size_t lc,
                                                       const Matrix<float>& vectors) const {
    const std::span<const std::uint32_t> current = links_.neighbors(n, lc);
    std::vector<std::uint32_t> list;
    list.reserve(current.size() + 1);
    list.assign(current.begin(), current.end());
    list.push_back(id);
    if (list.size() <= links_.max_degree(lc)) {
      return list;
    }
    const std::span<const float> nv = vectors.row(n);
    std::vector<Candidate> candidates;
    candidates.reserve(list.size());
    std::vector<std::uint32_t> protect;
    for (const std::uint32_t x : list) {
      candidates.emplace_back(dist_to(nv, x, vectors), x);
      if (lc == 0 && is_protected(n, x, id, id_parent)) {
        protect.push_back(x);
      }
    }
    assert(protect.size() <= links_.max_degree(lc));
    std::ranges::sort(candidates);
    return select_neighbors(std::span<const Candidate>(candidates), links_.max_degree(lc), protect,
                            node_dist(vectors));
  }

  friend struct GraphTestAccess;  // tests only: hand-built graphs (tests/graph_test_access.hpp)

  GraphParams params_;
  std::size_t child_cap_;
  LevelGenerator level_gen_;
  Links links_;
  ScratchPool<Visited> visited_pool_;  // one per running search_layer
  std::vector<std::uint8_t> levels_;
  std::vector<std::uint32_t> parent_;
  std::vector<std::uint32_t> children_;
  std::size_t size_ = 0;
  std::uint32_t entry_ = 0;
  std::size_t top_ = 0;
  std::size_t parent_fallbacks_ = 0;
};

// The class of every combination in use is compiled once, in hnsw.cpp (ADR 0001: the default
// plus the M4 ablations); that includes the plain three-argument search(). The counting
// search<Stats>() is a member template, so it is compiled where it is called (index_core.cpp,
// the bench, tests). Prefetch variants exist only on the default store and visited set.
extern template class HnswGraph<FlatLinkStore, GenerationVisited>;
extern template class HnswGraph<FlatLinkStore, GenerationVisited, NextNeighborPrefetch>;
extern template class HnswGraph<FlatLinkStore, GenerationVisited, AllNeighborsPrefetch>;
extern template class HnswGraph<FlatLinkStore, BitsetVisited>;
extern template class HnswGraph<FlatLinkStore, UnorderedSetVisited>;
extern template class HnswGraph<NestedLinkStore, GenerationVisited>;
extern template class HnswGraph<NestedLinkStore, BitsetVisited>;
extern template class HnswGraph<NestedLinkStore, UnorderedSetVisited>;

}  // namespace vindex::graph
