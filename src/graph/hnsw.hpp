#pragma once

// Single-threaded HNSW graph (SPEC §4, Malkov & Yashunin Algorithms 1-4), with two project rules:
//  - ADR 0001: the link store and visited set are policies (the defaults are a flat layer 0 and a
//    generation-stamped array; M2b adds the simple variants for the M4 ablations).
//  - ADR 0012: layer 0 keeps a protected bidirectional spanning tree, so it is strongly connected
//    after every insert and no node can become unreachable.
//
// The graph does not own vectors: every call takes the Matrix that holds them (row id = node id).
// Candidates are (distance, id) pairs compared lexicographically everywhere, so ties are
// deterministic and a search with ef >= size() is exactly brute force.

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <queue>
#include <span>
#include <utility>
#include <vector>

#include "distance/distance.hpp"
#include "graph/level.hpp"
#include "graph/link_store.hpp"
#include "graph/visited.hpp"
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

template <class Links, class Visited>
class HnswGraph {
 public:
  explicit HnswGraph(const GraphParams& p)
      : params_(p),
        child_cap_(p.child_cap != 0 ? p.child_cap : p.m0 / 2),
        level_gen_(p.seed, 1.0 / std::log(static_cast<double>(p.m))),
        links_(p.capacity, p.m, p.m0),
        visited_(p.capacity),
        levels_(p.capacity, 0),
        parent_(p.capacity, no_parent),
        children_(p.capacity, 0) {
    assert(p.m >= 2 && p.m0 >= p.m && child_cap_ >= 1 && child_cap_ + 1 <= p.m0);
  }

  /// Inserts node `id` (must equal size()) whose vector is vectors.row(id).
  void insert(std::uint32_t id, const Matrix<float>& vectors) {
    assert(id == size_ && id < params_.capacity);
    const std::size_t level = std::min<std::size_t>(level_gen_.next(), max_level);
    levels_[id] = static_cast<std::uint8_t>(level);
    links_.add_node(id, level);
    ++size_;
    if (id == 0) {  // first node: entry point and root of the spanning tree
      entry_ = 0;
      top_ = level;
      return;
    }

    const std::span<const float> q = vectors.row(id);
    Candidate ep{dist_to(q, entry_, vectors), entry_};
    for (std::size_t lc = top_; lc > level; --lc) {
      ep = greedy(q, ep, lc, vectors);
    }

    std::vector<Candidate> eps{ep};
    for (std::size_t lc = std::min(level, top_) + 1; lc-- > 0;) {
      std::vector<Candidate> w = search_layer(q, eps, params_.ef_construction, lc, vectors);
      std::vector<std::uint32_t> selected =
          select_neighbors(std::span<const Candidate>(w), params_.m, {}, node_dist(vectors));
      if (lc == 0) {
        const std::uint32_t p = choose_parent(q, id, w, vectors);
        parent_[id] = p;
        ++children_[p];
        if (std::ranges::find(selected, p) == selected.end()) {
          selected.push_back(p);  // tree edge id -> p (list may hold M + 1 <= M0 entries)
        }
      }
      links_.set_neighbors(id, lc, selected);
      for (const std::uint32_t n : selected) {
        connect(n, id, lc, vectors);
      }
      eps = std::move(w);
    }
    if (level > top_) {
      top_ = level;
      entry_ = id;
    }
  }

  /// The k nearest nodes to q (ascending (distance, id)), searching layer 0 with max(ef, k).
  [[nodiscard]] std::vector<Candidate> search(std::span<const float> q, std::size_t k,
                                              std::size_t ef, const Matrix<float>& vectors) const {
    if (size_ == 0) {
      return {};
    }
    Candidate ep{dist_to(q, entry_, vectors), entry_};
    for (std::size_t lc = top_; lc > 0; --lc) {
      ep = greedy(q, ep, lc, vectors);
    }
    std::vector<Candidate> w =
        search_layer(q, std::span<const Candidate>(&ep, 1), std::max(ef, k), 0, vectors);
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

  /// Levels are stored as uint8; the clamp is hit with probability M^-255 (never in practice).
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

  // ADR 0012 tree: edge a -> b is protected iff b's parent is a or a's parent is b.
  [[nodiscard]] bool is_protected(std::uint32_t a, std::uint32_t b) const {
    return parent_[b] == a || parent_[a] == b;
  }

  // Greedy descent on one upper layer (ef = 1). Strictly decreasing (distance, id): terminates.
  [[nodiscard]] Candidate greedy(std::span<const float> q, Candidate ep, std::size_t lc,
                                 const Matrix<float>& vectors) const {
    bool changed = true;
    while (changed) {
      changed = false;
      for (const std::uint32_t e : links_.neighbors(ep.second, lc)) {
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
  [[nodiscard]] std::vector<Candidate> search_layer(std::span<const float> q,
                                                    std::span<const Candidate> eps, std::size_t ef,
                                                    std::size_t lc,
                                                    const Matrix<float>& vectors) const {
    visited_.reset();
    std::priority_queue<Candidate, std::vector<Candidate>, std::greater<>> candidates;
    std::priority_queue<Candidate> results;
    for (const Candidate& e : eps) {
      if (visited_.insert(e.second)) {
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
      for (const std::uint32_t e : links_.neighbors(c.second, lc)) {
        if (!visited_.insert(e)) {
          continue;
        }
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
  // the cap, the nearest such node overall. One always exists: id - 1 tree edges among id nodes
  // put at most (id - 1) / cap < id nodes at the cap.
  [[nodiscard]] std::uint32_t choose_parent(std::span<const float> q, std::uint32_t id,
                                            std::span<const Candidate> w,
                                            const Matrix<float>& vectors) const {
    for (const auto& [d, x] : w) {
      if (children_[x] < child_cap_) {
        return x;
      }
    }
    Candidate best{std::numeric_limits<float>::infinity(), no_parent};
    for (std::uint32_t x = 0; x < id; ++x) {
      if (children_[x] < child_cap_) {
        best = std::min(best, Candidate{dist_to(q, x, vectors), x});
      }
    }
    assert(best.second != no_parent);
    return best.second;
  }

  // Adds the link n -> id on layer lc, shrinking n's list with the heuristic if it overflows.
  // On layer 0, n's tree edges (to its parent and to its children) are kept first.
  void connect(std::uint32_t n, std::uint32_t id, std::size_t lc, const Matrix<float>& vectors) {
    const std::span<const std::uint32_t> current = links_.neighbors(n, lc);
    std::vector<std::uint32_t> list(current.begin(), current.end());
    list.push_back(id);
    if (list.size() <= links_.max_degree(lc)) {
      links_.set_neighbors(n, lc, list);
      return;
    }
    const std::span<const float> nv = vectors.row(n);
    std::vector<Candidate> candidates;
    candidates.reserve(list.size());
    std::vector<std::uint32_t> protect;
    for (const std::uint32_t x : list) {
      candidates.emplace_back(dist_to(nv, x, vectors), x);
      if (lc == 0 && is_protected(n, x)) {
        protect.push_back(x);
      }
    }
    std::ranges::sort(candidates);
    const std::vector<std::uint32_t> kept = select_neighbors(
        std::span<const Candidate>(candidates), links_.max_degree(lc), protect, node_dist(vectors));
    links_.set_neighbors(n, lc, kept);
  }

  GraphParams params_;
  std::size_t child_cap_;
  LevelGenerator level_gen_;
  Links links_;
  mutable Visited visited_;  // single-threaded scratch (M6 makes it per thread)
  std::vector<std::uint8_t> levels_;
  std::vector<std::uint32_t> parent_;
  std::vector<std::uint32_t> children_;
  std::size_t size_ = 0;
  std::uint32_t entry_ = 0;
  std::size_t top_ = 0;
};

extern template class HnswGraph<FlatLinkStore, GenerationVisited>;

}  // namespace vindex::graph
