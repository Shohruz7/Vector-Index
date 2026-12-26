#pragma once

// The policy interfaces of HnswGraph:
//  - ADR 0001: where neighbour lists live (LinkStore) and how a traversal remembers visited nodes
//    (VisitedSet). Defaults: FlatLinkStore + GenerationVisited.
//  - M4: whether search_layer prefetches neighbour vectors (PrefetchPolicy). Default: NoPrefetch.
//  - M4: per-search counters (SearchStatsPolicy), a parameter of the search *functions*, not of
//    the graph, so plain search() is compiled with NoStats and contains no counting code.
//  - M9: which nodes a search may return (AcceptPolicy), also a parameter of the search functions.
// Every non-default implementation must give identical results (tests/hnsw_variants_test.cpp).
//
// The concepts require exactly the operations HnswGraph uses, nothing more, so every required
// operation has one meaning across implementations. Extra members (contains, set_neighbors) are
// test conveniences.

#include <cassert>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include "distance/prefetch.hpp"
#include "vindex/matrix.hpp"

namespace vindex::graph {

/// A view of one neighbour list. Its elements may be loaded on access, so read each one once.
template <class R>
concept NeighborRange = std::ranges::random_access_range<R> && std::ranges::sized_range<R> &&
                        std::convertible_to<std::ranges::range_reference_t<R>, std::uint32_t>;

/// list[i] for either kind of list: span indexes are unsigned, other views' are signed.
std::uint32_t id_at(const NeighborRange auto& list, std::size_t i) {
  return list.begin()[static_cast<std::ptrdiff_t>(i)];
}

template <class S>
concept LinkStore =
    std::constructible_from<S, std::size_t, std::size_t, std::size_t> &&  // (capacity, M, M0)
    requires(S s, const S cs, std::uint32_t id, std::size_t level, std::size_t n,
             const std::vector<std::uint32_t>& list) {
      s.add_node(id, level);  // may throw; resets id's lists on levels 0..level
      { cs.max_degree(level) } noexcept -> std::same_as<std::size_t>;
      { cs.neighbors(id, level) } -> NeighborRange;
      s.reserve_neighbors(id, level, n);                  // may throw; replace may then hold n ids
      { s.replace_neighbors(id, level, list) } noexcept;  // the insert's commit step
      // Heap bytes held (allocated capacity, not just size). O(nodes): not for hot loops.
      { cs.memory_bytes() } noexcept -> std::same_as<std::size_t>;
    };

template <class V>
concept VisitedSet = std::constructible_from<V, std::size_t> &&  // (capacity)
                     requires(V v, std::uint32_t id) {
                       { v.reset() } noexcept;                  // forget every visited id
                       { v.insert(id) } -> std::same_as<bool>;  // true if newly visited
                     };

// ---- vectors -----------------------------------------------------------------------------------

/// What row(i) of a RowSource returns: std::span<const T>.
template <class Rows>
using RowOf = decltype(std::declval<const Rows&>().row(std::size_t{0}));

/// Where a search reads vectors, row id = node id: a Matrix, or the rows of a mapped file.
template <class Rows>
concept RowSource = std::same_as<RowOf<Rows>, std::span<const float>> ||
                    std::same_as<RowOf<Rows>, std::span<const std::int8_t>>;

// ---- prefetch (M4) ---------------------------------------------------------------------------

/// search_layer calls before_scan(list) once before scanning a node's neighbour list, and
/// before_visit(list, i) before checking list[i].
template <class P>
concept PrefetchPolicy = requires(std::span<const std::uint32_t> list, std::size_t i,
                                  const Matrix<float>& vectors, const Matrix<std::int8_t>& codes) {
  { P::before_scan(list, vectors) } noexcept;
  { P::before_visit(list, i, vectors) } noexcept;
  { P::before_scan(list, codes) } noexcept;
  { P::before_visit(list, i, codes) } noexcept;
};

/// Today's behaviour: no software prefetch.
struct NoPrefetch {
  static void before_scan(const NeighborRange auto& /*list*/,
                          const RowSource auto& /*vectors*/) noexcept {}
  static void before_visit(const NeighborRange auto& /*list*/, std::size_t /*i*/,
                           const RowSource auto& /*vectors*/) noexcept {}
};

/// SPEC §6.1: while scanning a list, prefetch the next neighbour's vector (as hnswlib does).
struct NextNeighborPrefetch {
  template <class T>
  static void before_scan(const NeighborRange auto& /*list*/,
                          const Matrix<T>& /*vectors*/) noexcept {}
  template <class T>
  static void before_visit(const NeighborRange auto& list, std::size_t i,
                           const Matrix<T>& vectors) noexcept {
    if (i + 1 < list.size()) {
      distance::prefetch_row(vectors, id_at(list, i + 1));
    }
  }
};

/// Prefetch every neighbour's vector before the first distance of the list is computed, so the
/// loads overlap each other instead of one load per distance.
struct AllNeighborsPrefetch {
  template <class T>
  static void before_scan(const NeighborRange auto& list, const Matrix<T>& vectors) noexcept {
    for (const std::uint32_t id : list) {
      distance::prefetch_row(vectors, id);
    }
  }
  template <class T>
  static void before_visit(const NeighborRange auto& /*list*/, std::size_t /*i*/,
                           const Matrix<T>& /*vectors*/) noexcept {}
};

// ---- per-search counters (M4, SPEC §9) ---------------------------------------------------------

/// begin(layers) is called once per search, before any other hook. distance() for every distance
/// computed; visit() for every node newly added to the visited set; hop(layer) for every
/// neighbour list scanned (greedy steps on upper layers, expanded candidates on layer 0).
template <class S>
concept SearchStatsPolicy = requires(S s, std::size_t layer) {
  s.begin(layer);
  { s.distance() } noexcept;
  { s.visit() } noexcept;
  { s.hop(layer) } noexcept;
};

/// Counts nothing. Its hooks are empty, so a search instantiated with it has no counting code.
struct NoStats {
  static constexpr void begin(std::size_t /*layers*/) noexcept {}
  static constexpr void distance() noexcept {}
  static constexpr void visit() noexcept {}
  static constexpr void hop(std::size_t /*layer*/) noexcept {}
};

struct SearchCounters {
  std::size_t distance_computations = 0;
  std::size_t visited = 0;
  std::vector<std::size_t> hops_per_layer;  // [layer], sized top level + 1 by begin()
  std::size_t rerank_distances = 0;         // set by IndexCore, not by the graph

  void begin(std::size_t layers) {
    distance_computations = 0;
    visited = 0;
    rerank_distances = 0;
    hops_per_layer.assign(layers, 0);
  }
  void distance() noexcept { ++distance_computations; }
  void visit() noexcept { ++visited; }
  void hop(std::size_t layer) noexcept {
    assert(layer < hops_per_layer.size());
    ++hops_per_layer[layer];
  }
};

// ---- which nodes may be results (M9, ADR 0005) --------------------------------------------------

/// accept(id): whether a search may return the node. It walks through the others all the same.
template <class A>
concept AcceptPolicy = requires(const A& accept, std::uint32_t id) {
  { accept(id) } noexcept -> std::same_as<bool>;
};

/// An accept policy that also limits the work: a search calls spend() before each distance on
/// layer 0, and gives up, returning nothing, once it is false. The caller must tell that apart from
/// an empty result.
template <class A>
concept BudgetPolicy = AcceptPolicy<A> && requires(const A& accept) {
  { accept.spend() } noexcept -> std::same_as<bool>;
};

struct AcceptAll {
  constexpr bool operator()(std::uint32_t /*id*/) const noexcept { return true; }
};

static_assert(AcceptPolicy<AcceptAll>);
static_assert(SearchStatsPolicy<NoStats> && SearchStatsPolicy<SearchCounters>);
static_assert(PrefetchPolicy<NoPrefetch> && PrefetchPolicy<NextNeighborPrefetch> &&
              PrefetchPolicy<AllNeighborsPrefetch>);

}  // namespace vindex::graph
