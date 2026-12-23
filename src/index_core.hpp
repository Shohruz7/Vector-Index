#pragma once

// The Index implementation as a template over the graph type (M4). The public Index is
// IndexCore<DefaultGraph> behind a pimpl; vindex-bench runs the ablation variants (ADR 0001)
// through this same class, so every variant goes through exactly the public code path:
// the same validation, label mapping, cosine normalisation and all-or-nothing insert.
// Not installed; not part of the public API.

#include <algorithm>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <limits>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "distance/distance.hpp"
#include "graph/hnsw.hpp"
#include "scratch_pool.hpp"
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
        labels_(p.capacity, no_label),
        graph_(graph_params(p)),
        query_pool_(p.dims) {}

  // Lock order (ADR 0003): writer_gate_, then at most one of admission_ and the graph's link locks.

  void add(std::span<const float> vector, std::uint64_t label) {
    check_vector(vector, params_.dims, "Index::add");
    const std::shared_lock gate(writer_gate_);
    insert_checked(vector, label);
  }

  void add_batch(const Matrix<float>& vectors, std::size_t threads) {
    if (threads == 0) {
      throw InvalidArgument("Index::add_batch: threads must be >= 1");
    }
    if (threads > 1 && !Graph::concurrent_inserts) {
      throw InvalidArgument("Index::add_batch: this link store supports only threads = 1");
    }
    const std::size_t n = vectors.rows();
    if (n == 0) {
      return;
    }
    if (vectors.dims() != params_.dims) {
      throw InvalidArgument(std::format("Index::add_batch: vectors have {} dims, index has {}",
                                        vectors.dims(), params_.dims));
    }
    for (std::size_t i = 0; i < n; ++i) {
      check_vector(vectors.row(i), params_.dims, "Index::add_batch");
    }
    // Exclusive: no other writer can take a label or a slot between these checks and the inserts.
    const std::scoped_lock gate(writer_gate_);
    if (n > params_.capacity - next_id_) {
      throw InvalidArgument(std::format("Index::add_batch: {} vectors do not fit ({} of {} used)",
                                        n, next_id_, params_.capacity));
    }
    const std::uint64_t first = size();
    for (std::size_t i = 0; i < n; ++i) {
      if (label_to_id_.contains(first + i)) {
        throw InvalidArgument(
            std::format("Index::add_batch: label {} (row {}) is already used", first + i, i));
      }
    }
    if (threads == 1 || n == 1) {
      for (std::size_t i = 0; i < n; ++i) {
        insert_checked(vectors.row(i), first + i);
      }
      return;
    }

    std::atomic<std::size_t> next = 0;
    std::atomic<bool> failed = false;
    std::exception_ptr error;  // written by the one worker that sets `failed` first
    const auto work = [&] {
      try {
        for (std::size_t i = next++; i < n && !failed; i = next++) {
          insert_checked(vectors.row(i), first + i);
        }
      } catch (...) {
        if (!failed.exchange(true)) {
          error = std::current_exception();
        }
      }
    };
    {
      std::vector<std::jthread> pool;
      pool.reserve(std::min(threads, n) - 1);
      try {
        for (std::size_t t = 1; t < std::min(threads, n); ++t) {
          pool.emplace_back(work);
        }
      } catch (...) {  // could not start a thread: stop the others and report that
        if (!failed.exchange(true)) {
          error = std::current_exception();
        }
      }
      work();  // this thread is the last worker
    }  // jthreads join here
    if (error) {
      std::rethrow_exception(error);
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

  [[nodiscard]] std::size_t size() const noexcept { return graph_.size(); }
  [[nodiscard]] const IndexParams& params() const noexcept { return params_; }

  [[nodiscard]] IndexStats stats() const {
    IndexStats out;
    out.parent_fallbacks = graph_.parent_fallbacks();
    for (std::uint32_t id = 0; id < graph_.ids_end(); ++id) {
      if (graph_.linked(id)) {
        out.level_counts.resize(std::max(out.level_counts.size(), graph_.level(id) + 1), 0);
        ++out.level_counts[graph_.level(id)];
        ++out.size;
      }
    }
    out.top_level = out.size == 0 ? 0 : out.level_counts.size() - 1;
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
    typename ScratchPool<std::vector<float>>::Lease normalized;  // cosine only
    if (params_.metric == Metric::cosine) {
      normalized = query_pool_.borrow();
      std::ranges::copy(query, normalized->begin());
      distance::normalize(*normalized);
      query = *normalized;
    }
    const auto found = [&] {
      if constexpr (std::same_as<Stats, graph::NoStats>) {
        return graph_.search(query, k, ef, vectors_);  // the plain path
      } else {
        return graph_.search(query, k, ef, vectors_, stats);
      }
    }();
    std::vector<Neighbor> out;
    out.reserve(found.size());
    for (const auto& [d, id] : found) {
      out.push_back({.label = labels_[id], .distance = d});
    }
    return out;
  }

  // Strong guarantee: if this throws, the index is unchanged, except that a failed insert which
  // ran alongside others may leave its id (one slot of capacity) unused. Safe to call from
  // several threads. The caller has checked `v` and holds writer_gate_.
  void insert_checked(std::span<const float> v, std::uint64_t label) {
    std::uint32_t id = 0;
    {
      const std::scoped_lock lock(admission_);
      if (next_id_ >= params_.capacity) {
        throw InvalidArgument(
            std::format("Index::add: index is full (capacity {})", params_.capacity));
      }
      if (label == no_label) {
        throw InvalidArgument(
            "Index::add: label UINT64_MAX is reserved (no_label, used as padding)");
      }
      id = static_cast<std::uint32_t>(next_id_);
      if (!label_to_id_.emplace(label, id).second) {
        throw InvalidArgument(std::format("Index::add: duplicate label {}", label));
      }
      try {
        graph_.admit(id);
      } catch (...) {
        label_to_id_.erase(label);
        throw;
      }
      ++next_id_;
      if (size() == 0) {  // everyone else needs an entry point, so the first node links in here
        store(id, v, label);
        graph_.link(id, vectors_);  // the first node: cannot throw
        return;
      }
    }
    store(id, v, label);
    try {
      graph_.link(id, vectors_);
    } catch (...) {
      const std::scoped_lock lock(admission_);
      label_to_id_.erase(label);
      if (next_id_ == id + std::size_t{1}) {
        --next_id_;
      }
      throw;
    }
  }

  // Fills node id's row. No search reads it until graph_.link(id) publishes the node.
  void store(std::uint32_t id, std::span<const float> v, std::uint64_t label) {
    const std::span<float> dst = vectors_.row(id);
    std::ranges::copy(v, dst.begin());
    if (params_.metric == Metric::cosine) {
      distance::normalize(dst);
    }
    labels_[id] = label;
  }

  IndexParams params_;                 // first: validated before anything is allocated
  Matrix<float> vectors_;              // capacity rows; row id = node id
  std::vector<std::uint64_t> labels_;  // node id -> label
  std::shared_mutex writer_gate_;      // shared by add(), exclusive for add_batch()
  std::mutex admission_;               // guards the next two, and graph_.admit()
  std::unordered_map<std::uint64_t, std::uint32_t> label_to_id_;
  std::size_t next_id_ = 0;  // ids handed out; size() counts the completed ones
  Graph graph_;
  ScratchPool<std::vector<float>> query_pool_;  // normalised queries (cosine)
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
