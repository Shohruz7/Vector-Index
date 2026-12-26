#pragma once

// HNSW graph (SPEC §4, Malkov & Yashunin Algorithms 1-4), with these project rules:
//  - ADR 0001: the link store and visited set are policies (src/graph/policies.hpp); the defaults
//    are a flat layer 0 and a generation-stamped array, the simple variants serve M4's ablations.
//    M4 adds a third policy, software prefetch in search_layer (default: none).
//  - Per-search counters (M4) are a template parameter of search(), not of the graph: the
//    three-argument search() uses NoStats and so contains no counting code.
//  - ADR 0012: layer 0 keeps a protected bidirectional spanning tree, so it is strongly connected
//    after every insert and no node can become unreachable.
//  - ADR 0003: with the FlatLinkStore, any number of search() and link() calls may run at once.
//    Searches take no graph locks (only the scratch pool's, for a moment); link() locks one node's
//    list at a time. The order of the steps in link() is what keeps every visible node complete and
//    reachable: don't reorder them.
//
// The graph does not own vectors: every call takes the Matrix that holds them (row id = node id).
// Building is f32 only. Searching also works on int8 codes of the same rows (ADR 0004); the
// distances are then in code units.
// Candidates are (distance, id) pairs compared lexicographically everywhere, so ties are
// deterministic and a search with ef >= size() is exactly brute force.

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cassert>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <queue>
#include <span>
#include <thread>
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
/// Writes the result to `out`, which does not allocate if its capacity is at least `max`.
template <class Dist>
void select_neighbors(std::vector<std::uint32_t>& out, std::span<const Candidate> candidates,
                      std::size_t max, std::span<const std::uint32_t> protect, const Dist& dist) {
  out.assign(protect.begin(), protect.end());
  if (candidates.size() <= max) {
    for (const auto& [d, id] : candidates) {
      if (std::ranges::find(protect, id) == protect.end()) {
        out.push_back(id);
      }
    }
    return;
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
}

/// The same, returning a new list.
template <class Dist>
std::vector<std::uint32_t> select_neighbors(std::span<const Candidate> candidates, std::size_t max,
                                            std::span<const std::uint32_t> protect,
                                            const Dist& dist) {
  std::vector<std::uint32_t> out;
  select_neighbors(out, candidates, max, protect, dist);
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
        link_locks_(std::min<std::size_t>(p.capacity, max_link_locks)),
        levels_(p.capacity, 0),
        parent_(p.capacity, no_parent),
        children_(p.capacity),
        shared_(std::make_unique<Shared>()) {
    assert(p.m >= 2 && p.m0 >= p.m && child_cap_ >= 1 && child_cap_ + 1 <= p.m0);
  }

  /// Whether link() may run on several threads at once, and alongside search().
  static constexpr bool concurrent_inserts = std::same_as<Links, FlatLinkStore>;

  /// admit() + link(): inserts node `id`, whose vector is vectors.row(id). Ids are used in order.
  /// If it throws (e.g. std::bad_alloc), the graph is unchanged and the same id can be tried
  /// again. A failed insert still consumes one level draw, so a retried build differs from an
  /// uninterrupted one with the same seed.
  void insert(std::uint32_t id, const Matrix<float>& vectors) {
    admit(id);
    link(id, vectors);
  }

  /// Draws id's level and allocates its lists. Not thread-safe: callers run one admit() at a time.
  /// The first node must also be linked before the next admit().
  void admit(std::uint32_t id) {
    assert(id < params_.capacity);
    const std::size_t level = std::min<std::size_t>(level_gen_.next(), max_level);
    children_[id].store(closed, std::memory_order_relaxed);
    links_.add_node(id, level);
    levels_[id] = static_cast<std::uint8_t>(level);
    shared_->ids.store(id + std::size_t{1}, std::memory_order_release);
  }

  /// Links an admitted node, whose vector is already in vectors.row(id), into the graph.
  /// Everything that can throw happens before the first write another thread could see.
  void link(std::uint32_t id, const Matrix<float>& vectors) {
    const std::size_t level = levels_[id];
    const EntryPoint entry = entry_now();
    if (entry.id == no_entry) {  // first node: entry point and root of the spanning tree
      children_[id].store(0, std::memory_order_release);
      shared_->size.store(1, std::memory_order_relaxed);
      shared_->entry.store(pack({id, level}), std::memory_order_release);
      return;
    }

    // ---- 1. search, without locks; may throw ----
    const std::span<const float> q = vectors.row(id);
    NoStats none;
    Candidate ep{dist_to(q, entry.id, vectors), entry.id};
    for (std::size_t lc = entry.level; lc > level; --lc) {
      ep = greedy(q, ep, lc, vectors, none);
    }
    std::vector<std::vector<std::uint32_t>> selected(std::min(level, entry.level) + 1);  // [layer]
    std::vector<Candidate> w{ep};
    for (std::size_t lc = selected.size(); lc-- > 0;) {
      w = search_layer(q, w, params_.ef_construction, lc, vectors, none);
      selected[lc].reserve(params_.m + 1);  // + 1: the parent, on layer 0
      select_neighbors(selected[lc], std::span<const Candidate>(w), params_.m, {},
                       node_dist(vectors));
    }
    LinkScratch scratch(params_.m0 + 1);

    // ---- 2. reserve a parent; from here on, FlatLinkStore never throws ----
    const auto [parent, fallback] = reserve_parent(q, w, vectors);
    if (std::ranges::find(selected[0], parent) == selected[0].end()) {
      selected[0].push_back(parent);  // tree edge id -> parent (M + 1 <= M0 entries)
    }
    try {
      for (std::size_t lc = 0; lc < selected.size(); ++lc) {
        links_.reserve_neighbors(id, lc, selected[lc].size());
        for (const std::uint32_t n : selected[lc]) {
          links_.reserve_neighbors(n, lc, links_.neighbors(n, lc).size() + 1);
        }
      }
    } catch (...) {
      children_[parent].fetch_sub(1, std::memory_order_relaxed);
      throw;
    }

    // ---- 3. complete the node while no other thread can see it ----
    parent_[id] = parent;  // never changes again, so pruning can read it without a lock
    for (std::size_t lc = 0; lc < selected.size(); ++lc) {
      links_.replace_neighbors(id, lc, selected[lc]);
    }

    // ---- 4. publish: the parent first, so the node is never visible without both tree edges ----
    add_link(parent, id, 0, vectors, scratch);
    children_[id].store(0, std::memory_order_release);  // may now be a parent itself
    for (std::size_t lc = 0; lc < selected.size(); ++lc) {
      for (const std::uint32_t n : selected[lc]) {
        if (lc != 0 || n != parent) {
          add_link(n, id, lc, vectors, scratch);
        }
      }
    }
    if (fallback) {
      shared_->parent_fallbacks.fetch_add(1, std::memory_order_relaxed);
    }
    shared_->size.fetch_add(1, std::memory_order_relaxed);
    raise_entry({id, level});
  }

  /// Rebuilds a saved graph in this one, which must be new. Not thread-safe. `saved` was checked
  /// before (persist::IndexFile); link() then continues as if the build had never stopped, unless
  /// an insert had failed and given its id back.
  template <class Saved>
  void restore(const Saved& saved) {
    assert(ids_end() == 0 && saved.count() <= params_.capacity);
    const std::uint32_t n = saved.count();
    if (n == 0) {
      return;
    }
    std::size_t linked_nodes = 0;
    std::vector<std::uint32_t> list;
    for (std::uint32_t id = 0; id < n; ++id) {
      const std::size_t level = saved.level(id);
      links_.add_node(id, level);
      levels_[id] = static_cast<std::uint8_t>(level);
      parent_[id] = saved.parent(id);
      if (!saved.linked(id)) {
        children_[id].store(closed, std::memory_order_relaxed);
        continue;
      }
      ++linked_nodes;
      for (std::size_t lc = 0; lc <= level; ++lc) {
        saved.neighbors(id, lc, list);
        links_.reserve_neighbors(id, lc, list.size());
        links_.replace_neighbors(id, lc, list);
      }
    }
    for (std::uint32_t id = 0; id < n; ++id) {
      if (parent_[id] != no_parent) {
        children_[parent_[id]].fetch_add(1, std::memory_order_relaxed);
      }
    }
    level_gen_.skip(n);  // admit() draws one level per id
    shared_->parent_fallbacks.store(saved.parent_fallbacks(), std::memory_order_relaxed);
    shared_->size.store(linked_nodes, std::memory_order_relaxed);
    shared_->ids.store(n, std::memory_order_release);
    shared_->entry.store(pack({saved.entry_point(), saved.level(saved.entry_point())}),
                         std::memory_order_release);
  }

  /// What the plain search() counts with: nothing (tests assert this stays NoStats).
  using PlainStats = NoStats;

  /// The k nearest nodes to q (ascending (distance, id)), searching layer 0 with max(ef, k).
  [[nodiscard]] std::vector<Candidate> search(std::span<const float> q, std::size_t k,
                                              std::size_t ef, const Matrix<float>& vectors) const {
    PlainStats none;
    return search(q, k, ef, vectors, none);
  }

  /// The same over int8 codes (row id = node id), for a query already encoded.
  [[nodiscard]] std::vector<Candidate> search(std::span<const std::int8_t> q, std::size_t k,
                                              std::size_t ef,
                                              const Matrix<std::int8_t>& vectors) const {
    PlainStats none;
    return search(q, k, ef, vectors, none);
  }

  /// The same search, reporting its work to `stats` (begin(top_level() + 1) is called first, even
  /// on an empty graph). Results are identical to the three-argument search() for every Stats.
  /// Returns only nodes that `accept` allows, and max(ef, k) counts only those.
  template <RowSource Rows, SearchStatsPolicy Stats, AcceptPolicy Accept = AcceptAll>
  [[nodiscard]] std::vector<Candidate> search(RowOf<Rows> q, std::size_t k, std::size_t ef,
                                              const Rows& vectors, Stats& stats,
                                              const Accept& accept = {}) const {
    const EntryPoint entry = entry_now();
    stats.begin(entry.level + 1);
    if (entry.id == no_entry) {
      return {};
    }
    stats.distance();
    Candidate ep{dist_to(q, entry.id, vectors), entry.id};
    for (std::size_t lc = entry.level; lc > 0; --lc) {
      ep = greedy(q, ep, lc, vectors, stats);
    }
    const std::array<Candidate, 1> start{ep};
    std::vector<Candidate> w = search_layer(q, start, std::max(ef, k), 0, vectors, stats, accept);
    if (w.size() > k) {
      w.resize(k);
    }
    return w;
  }

  /// The k nearest nodes to q among the ids set in `bits`, by computing every distance. Adds to
  /// `stats` without calling begin(). Ids that aren't linked yet are skipped.
  template <RowSource Rows, SearchStatsPolicy Stats>
  [[nodiscard]] std::vector<Candidate> scan(RowOf<Rows> q, std::size_t k, const Rows& vectors,
                                            Stats& stats,
                                            std::span<const std::uint64_t> bits) const {
    std::vector<Candidate> best;  // a max-heap
    for (std::size_t w = 0; w < bits.size(); ++w) {
      for (std::uint64_t left = bits[w]; left != 0; left &= left - 1) {
        const auto id = static_cast<std::uint32_t>(
            (w * 64) + static_cast<std::size_t>(std::countr_zero(left)));
        if (!linked(id)) {
          continue;
        }
        stats.distance();
        const Candidate c{dist_to(q, id, vectors), id};
        if (best.size() < k) {
          best.push_back(c);
          std::ranges::push_heap(best);
        } else if (c < best.front()) {
          std::ranges::pop_heap(best);
          best.back() = c;
          std::ranges::push_heap(best);
        }
      }
    }
    std::ranges::sort_heap(best);
    return best;
  }

  // ---- read-only inspection (tests, stats) ----
  /// Completed inserts. Ids run from 0 to size() - 1, unless a link() that ran alongside others
  /// failed and left a gap: then up to ids_end() - 1, skipping ids that are not linked().
  [[nodiscard]] std::size_t size() const noexcept {
    return shared_->size.load(std::memory_order_relaxed);
  }
  [[nodiscard]] std::size_t ids_end() const noexcept {
    return shared_->ids.load(std::memory_order_acquire);
  }
  [[nodiscard]] bool linked(std::uint32_t id) const {
    return children_.at(id).load(std::memory_order_acquire) != closed;
  }
  /// 0 if the graph is empty.
  [[nodiscard]] std::uint32_t entry_point() const noexcept {
    const EntryPoint e = entry_now();
    return e.id == no_entry ? 0 : e.id;
  }
  [[nodiscard]] std::size_t top_level() const noexcept { return entry_now().level; }
  [[nodiscard]] std::size_t level(std::uint32_t id) const { return levels_.at(id); }
  [[nodiscard]] auto neighbors(std::uint32_t id, std::size_t lc) const {
    return links_.neighbors(id, lc);
  }
  [[nodiscard]] std::size_t max_degree(std::size_t lc) const { return links_.max_degree(lc); }
  [[nodiscard]] std::uint32_t parent(std::uint32_t id) const { return parent_.at(id); }
  [[nodiscard]] std::uint32_t children(std::uint32_t id) const {
    return children_.at(id).load(std::memory_order_relaxed);
  }
  [[nodiscard]] std::size_t child_cap() const noexcept { return child_cap_; }
  /// Inserts whose parent came from the full-scan fallback (ADR 0012), not from the candidates.
  [[nodiscard]] std::size_t parent_fallbacks() const noexcept {
    return shared_->parent_fallbacks.load(std::memory_order_relaxed);
  }
  /// Heap bytes held by the neighbour lists (LinkStore::memory_bytes). O(size()).
  [[nodiscard]] std::size_t links_bytes() const noexcept { return links_.memory_bytes(); }

  /// Levels are stored as uint8. Unreachable in practice: U has 53 bits, so the largest level
  /// the generator can return is floor(53 ln 2 / ln M) <= 53 (for M >= 2).
  static constexpr std::size_t max_level = 255;

 private:
  static constexpr std::size_t max_link_locks = 4096;  // node id uses lock id % count
  // children_ value of a node that can't be a parent yet, because it isn't linked. It reads as
  // "over the cap", so choosing a parent needs no extra check.
  static constexpr std::uint32_t closed = std::numeric_limits<std::uint32_t>::max();
  static constexpr std::uint32_t no_entry = std::numeric_limits<std::uint32_t>::max();

  struct EntryPoint {
    std::uint32_t id = no_entry;
    std::size_t level = 0;
  };

  // The counters inserts write. Kept apart from the members every search reads on each hop, so
  // writing them doesn't evict those from other cores' caches (and the graph stays movable).
  struct Shared {
    std::atomic<std::uint64_t> entry{pack({})};  // one word: a level never pairs with another id
    std::atomic<std::size_t> ids{0};
    std::atomic<std::size_t> size{0};
    std::atomic<std::size_t> parent_fallbacks{0};
  };

  // Buffers for add_link(), allocated up front because it must not throw.
  struct LinkScratch {
    explicit LinkScratch(std::size_t n) {
      list.reserve(n);
      candidates.reserve(n);
      protect.reserve(n);
      out.reserve(n);
    }
    std::vector<std::uint32_t> list;
    std::vector<Candidate> candidates;
    std::vector<std::uint32_t> protect;
    std::vector<std::uint32_t> out;
  };

  [[nodiscard]] static constexpr std::uint64_t pack(EntryPoint e) noexcept {
    return (std::uint64_t{e.level} << 32U) | e.id;
  }
  [[nodiscard]] EntryPoint entry_now() const noexcept {
    const std::uint64_t e = shared_->entry.load(std::memory_order_acquire);
    return {.id = static_cast<std::uint32_t>(e), .level = e >> 32U};
  }
  void raise_entry(EntryPoint e) noexcept {
    std::uint64_t current = shared_->entry.load(std::memory_order_relaxed);
    while (e.level > current >> 32U &&
           !shared_->entry.compare_exchange_weak(current, pack(e), std::memory_order_release,
                                                 std::memory_order_relaxed)) {
    }
  }

  template <RowSource Rows>
  [[nodiscard]] float dist_to(RowOf<Rows> q, std::uint32_t id, const Rows& vectors) const {
    const float d = distance::distance(params_.metric, q, vectors.row(id));
    if constexpr (requires { Rows::unchecked; }) {
      // A NaN would break the ordering that the heaps and sorts rely on.
      return std::isnan(d) ? std::numeric_limits<float>::infinity() : d;
    }
    return d;
  }

  [[nodiscard]] auto node_dist(const Matrix<float>& vectors) const {
    return [this, &vectors](std::uint32_t a, std::uint32_t b) {
      return distance::distance(params_.metric, vectors.row(a), vectors.row(b));
    };
  }

  // Greedy descent on one upper layer (ef = 1). Strictly decreasing (distance, id): terminates.
  template <RowSource Rows, SearchStatsPolicy Stats>
  [[nodiscard]] Candidate greedy(RowOf<Rows> q, Candidate ep, std::size_t lc, const Rows& vectors,
                                 Stats& stats) const {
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
  // Nodes that `accept` rejects are expanded like the others but never become results.
  template <RowSource Rows, SearchStatsPolicy Stats, AcceptPolicy Accept = AcceptAll>
  [[nodiscard]] std::vector<Candidate> search_layer(RowOf<Rows> q, std::span<const Candidate> eps,
                                                    std::size_t ef, std::size_t lc,
                                                    const Rows& vectors, Stats& stats,
                                                    const Accept& accept = {}) const {
    const auto lease = visited_pool_.borrow();
    Visited& visited = *lease;
    visited.reset();
    std::priority_queue<Candidate, std::vector<Candidate>, std::greater<>> candidates;
    std::priority_queue<Candidate> results;
    for (const Candidate& e : eps) {
      if (visited.insert(e.second)) {
        stats.visit();
        candidates.push(e);
        if (accept(e.second)) {
          results.push(e);
          if (results.size() > ef) {
            results.pop();
          }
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
      const auto list = links_.neighbors(c.second, lc);
      Prefetch::before_scan(list, vectors);
      for (std::size_t i = 0; i < list.size(); ++i) {
        Prefetch::before_visit(list, i, vectors);
        const std::uint32_t e = id_at(list, i);
        if (!visited.insert(e)) {
          continue;
        }
        if constexpr (BudgetPolicy<Accept>) {
          if (!accept.spend()) {
            return {};
          }
        }
        stats.visit();
        stats.distance();
        const Candidate ce{dist_to(q, e, vectors), e};
        if (results.size() < ef || ce < results.top()) {
          candidates.push(ce);
          if (accept(e)) {
            results.push(ce);
            if (results.size() > ef) {
              results.pop();
            }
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

  // Takes one child slot of x, unless x is at the cap (or not linked yet).
  [[nodiscard]] bool take_child_slot(std::uint32_t x) noexcept {
    std::uint32_t n = children_[x].load(std::memory_order_acquire);
    while (n < child_cap_) {
      if (children_[x].compare_exchange_weak(n, n + 1, std::memory_order_acquire)) {
        return true;
      }
    }
    return false;
  }

  // ADR 0012: the parent is the closest candidate below the child cap; if every candidate is at
  // the cap, the nearest such node overall (returned with fallback = true).
  //
  // The outer loop ends. n linked nodes have n - 1 tree edges between them, so they can only all be
  // at the cap if another insert holds a slot. That insert can no longer fail, and once it is
  // linked, its node has free slots. Alone, the first pass always finds a node.
  [[nodiscard]] std::pair<std::uint32_t, bool> reserve_parent(std::span<const float> q,
                                                              std::span<const Candidate> w,
                                                              const Matrix<float>& vectors) {
    for (const auto& [d, x] : w) {
      if (take_child_slot(x)) {
        return {x, false};
      }
    }
    while (true) {
      std::uint32_t best = no_parent;
      float best_d = 0.0F;
      const auto end = static_cast<std::uint32_t>(ids_end());
      for (std::uint32_t x = 0; x < end; ++x) {
        if (children_[x].load(std::memory_order_acquire) >= child_cap_) {
          continue;
        }
        const float d = dist_to(q, x, vectors);
        if (best == no_parent || d < best_d) {
          best = x;
          best_d = d;
        }
      }
      if (best == no_parent) {
        std::this_thread::yield();
      } else if (take_child_slot(best)) {
        return {best, true};
      }
    }
  }

  // Adds the link n -> id on layer lc, shrinking n's list with the heuristic if it overflows. On
  // layer 0, n's tree edges (to its parent and to its children) are kept first (ADR 0012). The
  // new list is computed from the current one under n's lock, so no concurrent link is lost.
  // noexcept: a half-published insert can't be undone, so stopping is the only safe outcome.
  // NOLINTNEXTLINE(bugprone-exception-escape): buffers are pre-sized; only a broken mutex throws
  void add_link(std::uint32_t n, std::uint32_t id, std::size_t lc, const Matrix<float>& vectors,
                LinkScratch& s) noexcept {
    const std::scoped_lock lock(link_locks_[n % link_locks_.size()]);
    const auto current = links_.neighbors(n, lc);
    s.list.resize(current.size());
    std::ranges::copy(current, s.list.begin());
    s.list.push_back(id);
    if (s.list.size() <= links_.max_degree(lc)) {
      links_.replace_neighbors(n, lc, s.list);
      return;
    }
    const std::span<const float> nv = vectors.row(n);
    s.candidates.clear();
    s.protect.clear();
    for (const std::uint32_t x : s.list) {
      s.candidates.emplace_back(dist_to(nv, x, vectors), x);
      if (lc == 0 && (parent_[x] == n || parent_[n] == x)) {
        s.protect.push_back(x);
      }
    }
    assert(s.protect.size() <= links_.max_degree(lc));
    std::ranges::sort(s.candidates);
    select_neighbors(s.out, std::span<const Candidate>(s.candidates), links_.max_degree(lc),
                     s.protect, node_dist(vectors));
    links_.replace_neighbors(n, lc, s.out);
  }

  friend struct GraphTestAccess;  // tests only: hand-built graphs (tests/graph_test_access.hpp)

  GraphParams params_;
  std::size_t child_cap_;
  LevelGenerator level_gen_;
  Links links_;
  ScratchPool<Visited> visited_pool_;  // one per running search_layer
  std::vector<std::mutex> link_locks_;
  std::vector<std::uint8_t> levels_;                  // set by admit()
  std::vector<std::uint32_t> parent_;                 // set once, before the node is visible
  std::vector<std::atomic<std::uint32_t>> children_;  // slots taken, or `closed`
  std::unique_ptr<Shared> shared_;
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
