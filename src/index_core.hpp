#pragma once

// The Index implementation as a template over the graph type (M4). The public Index is
// IndexCore<DefaultGraph> behind a pimpl; vindex-bench runs the ablation variants (ADR 0001)
// through this same class, so every variant goes through exactly the public code path:
// the same validation, label mapping, cosine normalisation and all-or-nothing insert.
// Not installed; not part of the public API.

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "distance/distance.hpp"
#include "graph/hnsw.hpp"
#include "vindex/error.hpp"
#include "vindex/index.hpp"
#include "vindex/matrix.hpp"

namespace vindex {

using DefaultGraph = graph::HnswGraph<graph::FlatLinkStore, graph::GenerationVisited>;

namespace detail {

/// Throws InvalidArgument (naming the field) if a parameter is out of range; returns a copy of p.
[[nodiscard]] IndexParams validated(const IndexParams& p);

/// Throws InvalidArgument on a dims mismatch, a non-finite value, or a squared norm above
/// FLT_MAX / 4 (distances could overflow). `what` prefixes the message.
void check_vector(std::span<const float> v, std::size_t dims, const char* what);

[[nodiscard]] graph::GraphParams graph_params(const IndexParams& p);

template <class Graph>
class IndexCore {
 public:
  explicit IndexCore(const IndexParams& p)
      : params_(validated(p)),
        vectors_(p.capacity, p.dims),
        graph_(graph_params(p)),
        scratch_(1, p.dims) {
    labels_.reserve(p.capacity);
  }

  void add(std::span<const float> vector, std::uint64_t label) {
    check_vector(vector, params_.dims, "Index::add");
    if (labels_.size() >= params_.capacity) {
      throw InvalidArgument(
          std::format("Index::add: index is full (capacity {})", params_.capacity));
    }
    if (label == no_label) {
      throw InvalidArgument("Index::add: label UINT64_MAX is reserved (no_label, used as padding)");
    }
    if (label_to_id_.contains(label)) {
      throw InvalidArgument(std::format("Index::add: duplicate label {}", label));
    }
    insert_checked(vector, label);
  }

  void add_batch(const Matrix<float>& vectors) {
    const std::size_t n = vectors.rows();
    if (n == 0) {
      return;
    }
    if (vectors.dims() != params_.dims) {
      throw InvalidArgument(std::format("Index::add_batch: vectors have {} dims, index has {}",
                                        vectors.dims(), params_.dims));
    }
    if (n > params_.capacity - labels_.size()) {
      throw InvalidArgument(std::format("Index::add_batch: {} vectors do not fit ({} of {} used)",
                                        n, labels_.size(), params_.capacity));
    }
    const std::uint64_t first = labels_.size();
    for (std::size_t i = 0; i < n; ++i) {
      check_vector(vectors.row(i), params_.dims, "Index::add_batch");
      if (label_to_id_.contains(first + i)) {
        throw InvalidArgument(
            std::format("Index::add_batch: label {} (row {}) is already used", first + i, i));
      }
    }
    for (std::size_t i = 0; i < n; ++i) {
      insert_checked(vectors.row(i), first + i);
    }
  }

  /// Plain search: calls the graph's three-argument search(), which counts nothing.
  [[nodiscard]] std::vector<Neighbor> search(std::span<const float> query, std::size_t k,
                                             std::size_t ef) const {
    graph::NoStats none;
    return search_impl(query, k, ef, none, "Index::search");
  }

  [[nodiscard]] SearchWithStats search_with_stats(std::span<const float> query, std::size_t k,
                                                  std::size_t ef) const {
    graph::SearchCounters c;
    SearchWithStats out;
    out.neighbors = search_impl(query, k, ef, c, "Index::search_with_stats");
    out.stats.distance_computations = c.distance_computations;
    out.stats.visited = c.visited;
    out.stats.hops_per_layer = std::move(c.hops_per_layer);
    return out;
  }

  [[nodiscard]] SearchResult search(const Matrix<float>& queries, std::size_t k,
                                    std::size_t ef) const {
    if (k == 0) {
      throw InvalidArgument("Index::search: k must be >= 1");
    }
    if (!queries.empty() && queries.dims() != params_.dims) {
      throw InvalidArgument(std::format("Index::search: queries have {} dims, index has {}",
                                        queries.dims(), params_.dims));
    }
    SearchResult r{.labels = Matrix<std::uint64_t>(queries.rows(), k),
                   .distances = Matrix<float>(queries.rows(), k)};
    for (std::size_t q = 0; q < queries.rows(); ++q) {
      const std::vector<Neighbor> found = search(queries.row(q), k, ef);
      const std::span<std::uint64_t> labels = r.labels.row(q);
      const std::span<float> dists = r.distances.row(q);
      std::ranges::fill(labels, no_label);
      std::ranges::fill(dists, std::numeric_limits<float>::infinity());
      for (std::size_t i = 0; i < found.size(); ++i) {
        labels[i] = found[i].label;
        dists[i] = found[i].distance;
      }
    }
    return r;
  }

  [[nodiscard]] std::size_t size() const noexcept { return labels_.size(); }
  [[nodiscard]] const IndexParams& params() const noexcept { return params_; }

  [[nodiscard]] IndexStats stats() const {
    IndexStats out;
    out.size = graph_.size();
    out.parent_fallbacks = graph_.parent_fallbacks();
    if (out.size == 0) {
      return out;
    }
    out.top_level = graph_.top_level();
    out.level_counts.assign(out.top_level + 1, 0);
    for (std::size_t id = 0; id < out.size; ++id) {
      ++out.level_counts.at(graph_.level(static_cast<std::uint32_t>(id)));
    }
    return out;
  }

  /// Heap bytes held by the neighbour lists. O(size()).
  [[nodiscard]] std::size_t links_bytes() const noexcept { return graph_.links_bytes(); }

  [[nodiscard]] const Graph& graph() const noexcept { return graph_; }
  [[nodiscard]] const Matrix<float>& vectors() const noexcept { return vectors_; }
  [[nodiscard]] std::uint64_t label(std::uint32_t id) const { return labels_.at(id); }

 private:
  template <class Stats>
  [[nodiscard]] std::vector<Neighbor> search_impl(std::span<const float> query, std::size_t k,
                                                  std::size_t ef, Stats& stats,
                                                  const char* what) const {
    if (k == 0) {
      throw InvalidArgument(std::format("{}: k must be >= 1", what));
    }
    check_vector(query, params_.dims, what);
    const auto found = [&] {
      if constexpr (std::same_as<Stats, graph::NoStats>) {
        return graph_.search(prepare_query(query), k, ef, vectors_);  // the plain path
      } else {
        return graph_.search(prepare_query(query), k, ef, vectors_, stats);
      }
    }();
    std::vector<Neighbor> out;
    out.reserve(found.size());
    for (const auto& [d, id] : found) {
      out.push_back({.label = labels_[id], .distance = d});
    }
    return out;
  }

  // Copies q into scratch (normalised for cosine) and returns it; otherwise returns q itself.
  [[nodiscard]] std::span<const float> prepare_query(std::span<const float> q) const {
    if (params_.metric != Metric::cosine) {
      return q;
    }
    std::ranges::copy(q, scratch_.row(0).begin());
    distance::normalize(scratch_.row(0));
    return scratch_.row(0);
  }

  // Strong guarantee: if this throws, the index is unchanged. The row written is past size(),
  // so it is unused until the insert commits; the graph insert is itself all-or-nothing; the
  // label entry is rolled back; labels_.push_back cannot throw (capacity reserved up front).
  void insert_checked(std::span<const float> v, std::uint64_t label) {
    const auto id = static_cast<std::uint32_t>(labels_.size());
    const std::span<float> dst = vectors_.row(id);
    std::ranges::copy(v, dst.begin());
    if (params_.metric == Metric::cosine) {
      distance::normalize(dst);
    }
    label_to_id_.emplace(label, id);
    try {
      graph_.insert(id, vectors_);
    } catch (...) {
      label_to_id_.erase(label);
      throw;
    }
    labels_.push_back(label);
  }

  IndexParams params_;                 // first: validated before anything is allocated
  Matrix<float> vectors_;              // capacity rows; row id = node id
  std::vector<std::uint64_t> labels_;  // node id -> label
  std::unordered_map<std::uint64_t, std::uint32_t> label_to_id_;
  Graph graph_;
  mutable Matrix<float> scratch_;  // normalised query (cosine); single-threaded, like the graph
};

// Compiled once, in index_core.cpp: the default and the M4 ablation variants vindex-bench runs.
using NestedGraph = graph::HnswGraph<graph::NestedLinkStore, graph::GenerationVisited>;
using UnorderedGraph = graph::HnswGraph<graph::FlatLinkStore, graph::UnorderedSetVisited>;
using BitsetGraph = graph::HnswGraph<graph::FlatLinkStore, graph::BitsetVisited>;
using NextPrefetchGraph =
    graph::HnswGraph<graph::FlatLinkStore, graph::GenerationVisited, graph::NextNeighborPrefetch>;
using AllPrefetchGraph =
    graph::HnswGraph<graph::FlatLinkStore, graph::GenerationVisited, graph::AllNeighborsPrefetch>;

extern template class IndexCore<DefaultGraph>;
extern template class IndexCore<NestedGraph>;
extern template class IndexCore<UnorderedGraph>;
extern template class IndexCore<BitsetGraph>;
extern template class IndexCore<NextPrefetchGraph>;
extern template class IndexCore<AllPrefetchGraph>;

}  // namespace detail
}  // namespace vindex
