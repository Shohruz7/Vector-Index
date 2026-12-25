#pragma once

// The Index implementation as a template over the graph type (M4). The public Index is
// IndexCore<DefaultGraph> behind a pimpl; vindex-bench runs the ablation variants (ADR 0001)
// through this same class, so every variant goes through exactly the public code path:
// the same validation, label mapping, cosine normalisation and all-or-nothing insert.
// Not installed; not part of the public API.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "distance/distance.hpp"
#include "graph/hnsw.hpp"
#include "persist/index_file.hpp"
#include "persist/mapped_rows.hpp"
#include "persist/posix_file.hpp"
#include "quant/scalar_quantizer.hpp"
#include "scratch_pool.hpp"
#include "vindex/error.hpp"
#include "vindex/index.hpp"
#include "vindex/matrix.hpp"

namespace vindex {

using DefaultGraph = persist::SavedGraph;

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

  /// See Index::load and, for a file opened with RowCheck::skip, Index::open_mmap.
  explicit IndexCore(persist::IndexFile file)
    requires std::same_as<Graph, persist::SavedGraph>
      : params_(params_of(file.header())),
        vectors_(file.header().int8 || file.row_check() == persist::RowCheck::skip
                     ? Matrix<float>()
                     : Matrix<float>(params_.capacity, params_.dims)),
        labels_(params_.capacity, no_label),
        next_id_(file.count()),
        graph_(graph_params(params_)),
        query_pool_(params_.dims) {
    label_to_id_.reserve(next_id_);
    for (std::uint32_t id = 0; id < file.count(); ++id) {
      labels_[id] = file.label(id);
      if (file.linked(id) && !label_to_id_.emplace(labels_[id], id).second) {
        throw FormatError(
            std::format("{}: section 'labels': label {} is used twice", file.name(), labels_[id]));
      }
    }
    graph_.restore(file);
    if (!file.header().int8 && file.row_check() == persist::RowCheck::full) {
      std::ranges::copy(file.rows(), vectors_.data().begin());
      return;
    }
    rows_origin_ = file.origin();
    if (!file.header().int8) {
      mapped_ = std::move(file).take_rows();
      return;
    }
    auto q = std::make_unique<Quantized>(
        Quantized{.quantizer = quant::ScalarQuantizer::from_parts(
                      params_.metric, file.header().scale, file.header().offset),
                  .codes = Matrix<std::int8_t>(next_id_, params_.dims),
                  .raw = {},
                  .query_pool = ScratchPool<std::vector<std::int8_t>>(params_.dims)});
    std::ranges::copy(file.codes(), q->codes.data().begin());
    q->raw = std::move(file).take_rows();
    quantized_ = std::move(q);
  }

  // Lock order (ADR 0003): writer_gate_, then at most one of admission_ and the graph's link locks.

  void add(std::span<const float> vector, std::uint64_t label) {
    check_vector(vector, params_.dims, "Index::add");
    const std::shared_lock gate(writer_gate_);
    check_writable("Index::add");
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
    check_writable("Index::add_batch");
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
                                             std::size_t ef, std::size_t rerank_k = 0) const {
    graph::NoStats none;
    return search_impl(query, k, ef, rerank_k, none, "Index::search");
  }

  [[nodiscard]] SearchWithStats search_with_stats(std::span<const float> query, std::size_t k,
                                                  std::size_t ef, std::size_t rerank_k = 0) const {
    graph::SearchCounters c;
    SearchWithStats out;
    out.neighbors = search_impl(query, k, ef, rerank_k, c, "Index::search_with_stats");
    out.stats.distance_computations = c.distance_computations;
    out.stats.visited = c.visited;
    out.stats.hops_per_layer = std::move(c.hops_per_layer);
    out.stats.rerank_distances = c.rerank_distances;
    return out;
  }

  [[nodiscard]] SearchResult search(const Matrix<float>& queries, std::size_t k, std::size_t ef,
                                    std::size_t rerank_k = 0) const {
    check_search(k, rerank_k, "Index::search");  // also for an empty batch
    if (!queries.empty() && queries.dims() != params_.dims) {
      throw InvalidArgument(std::format("Index::search: queries have {} dims, index has {}",
                                        queries.dims(), params_.dims));
    }
    SearchResult r{.labels = Matrix<std::uint64_t>(queries.rows(), k),
                   .distances = Matrix<float>(queries.rows(), k)};
    for (std::size_t q = 0; q < queries.rows(); ++q) {
      const std::vector<Neighbor> found = search(queries.row(q), k, ef, rerank_k);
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

  /// See Index::quantize. Everything that can throw happens before the index changes; writing the
  /// file is last, so no allocation can fail with a file already there.
  void quantize(const std::filesystem::path& path) {
    const std::scoped_lock gate(writer_gate_);
    if (quantized_) {
      throw InvalidArgument("Index::quantize: the index is already quantized");
    }
    check_writable("Index::quantize");
    if (next_id_ == 0) {
      throw InvalidArgument("Index::quantize: the index is empty");
    }
    // Rows below next_id_: a failed insert that left a gap left a finite, never-returned vector.
    const auto quantizer = quant::ScalarQuantizer::train(params_.metric, vectors_, next_id_);
    auto q = std::make_unique<Quantized>(
        Quantized{.quantizer = quantizer,
                  .codes = Matrix<std::int8_t>(next_id_, params_.dims),
                  .raw = {},
                  .query_pool = ScratchPool<std::vector<std::int8_t>>(params_.dims)});
    for (std::size_t i = 0; i < next_id_; ++i) {
      q->quantizer.encode(vectors_.row(i), q->codes.row(i));
    }
    q->raw = persist::MappedRows::spill(path, vectors_, next_id_);
    static_assert(std::is_nothrow_move_assignable_v<Matrix<float>>);
    quantized_ = std::move(q);
    vectors_ = Matrix<float>();
  }

  [[nodiscard]] bool quantized() const noexcept { return quantized_ != nullptr; }

  /// See Index::save. Holding the gate exclusively means that no insert is half done.
  void save(const std::filesystem::path& path,
            const persist::FileOps& ops = persist::posix_ops) const
    requires std::same_as<Graph, persist::SavedGraph>
  {
    const std::scoped_lock gate(writer_gate_);
    persist::IndexImage image{.params = params_,
                              .graph = &graph_,
                              .count = next_id_,
                              .rows = {},
                              .codes = {},
                              .labels = labels_,
                              .origin = rows_origin_};
    if (quantized_) {
      image.rows = quantized_->raw.data();
      image.codes = quantized_->codes.data();
      image.scale = quantized_->quantizer.scale();
      image.offset = quantized_->quantizer.offset();
    } else if (mapped_) {
      image.rows = mapped_->data();
    } else {
      image.rows = vectors_.data().first(next_id_ * vectors_.stride());
    }
    persist::write_index(path, image, ops);
  }

  [[nodiscard]] IndexMemory memory() const {
    const std::scoped_lock gate(writer_gate_);  // the lists must not grow while they are counted
    IndexMemory m;
    m.f32_heap_bytes = vectors_.data().size_bytes();
    m.link_bytes = graph_.links_bytes();
    if (quantized_) {
      m.f32_file_bytes = quantized_->raw.size_bytes();
      m.code_bytes = quantized_->codes.data().size_bytes();
    } else if (mapped_) {
      m.f32_file_bytes = mapped_->size_bytes();
    }
    return m;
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
  /// The f32 rows on the heap: empty after quantize() or in a mapped index.
  [[nodiscard]] const Matrix<float>& vectors() const noexcept { return vectors_; }
  [[nodiscard]] std::uint64_t label(std::uint32_t id) const { return labels_.at(id); }

 private:
  // What quantize() builds; null while the index is f32.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): only brace-built, quantizer included
  struct Quantized {
    quant::ScalarQuantizer quantizer;
    Matrix<std::int8_t> codes;                         // row id = node id
    persist::MappedRows raw;                           // the f32 rows, for re-ranking
    ScratchPool<std::vector<std::int8_t>> query_pool;  // encoded queries
  };

  [[nodiscard]] static IndexParams params_of(const persist::Header& h) {
    return {.dims = h.dims,
            .metric = h.metric,
            .m = h.m,
            .ef_construction = h.ef_construction,
            .capacity = h.capacity,
            .seed = h.seed};
  }

  void check_writable(const char* what) const {
    if (quantized_) {
      throw InvalidArgument(std::format("{}: a quantized index is read-only", what));
    }
    if (mapped_) {
      throw InvalidArgument(std::format(
          "{}: an index from open_mmap() is read-only; load() gives a writable one", what));
    }
  }

  void check_search(std::size_t k, std::size_t rerank_k, const char* what) const {
    if (k == 0) {
      throw InvalidArgument(std::format("{}: k must be >= 1", what));
    }
    if (rerank_k != 0 && rerank_k < k) {
      throw InvalidArgument(
          std::format("{}: rerank_k must be 0 or >= k ({}), got {}", what, k, rerank_k));
    }
    if (rerank_k != 0 && !quantized_) {
      throw InvalidArgument(std::format("{}: rerank_k needs a quantized index", what));
    }
  }

  // The graph over the codes, then either a conversion of its distances or an exact re-rank.
  // `query` is checked and, for cosine, normalised.
  template <class Stats>
  [[nodiscard]] std::vector<graph::Candidate> search_codes(std::span<const float> query,
                                                           std::size_t k, std::size_t ef,
                                                           std::size_t rerank_k,
                                                           Stats& stats) const {
    const Quantized& q = *quantized_;
    const auto code = q.query_pool.borrow();
    q.quantizer.encode(query, *code);
    const std::span<const std::int8_t> encoded(*code);
    const std::size_t wanted = std::max(k, rerank_k);
    std::vector<graph::Candidate> found = [&] {
      if constexpr (std::same_as<Stats, graph::NoStats>) {
        return graph_.search(encoded, wanted, ef, q.codes);
      } else {
        return graph_.search(encoded, wanted, ef, q.codes, stats);
      }
    }();
    if (rerank_k == 0) {
      for (auto& [d, id] : found) {
        d = q.quantizer.to_metric(d);
      }
      return found;
    }
    for (auto& [d, id] : found) {
      d = distance::distance(params_.metric, query, q.raw.row(id));
      if (std::isnan(d)) {  // a damaged row after open_mmap(); a NaN would break the sort
        d = std::numeric_limits<float>::infinity();
      }
    }
    if constexpr (!std::same_as<Stats, graph::NoStats>) {
      stats.rerank_distances = found.size();
    }
    std::ranges::sort(found);
    found.resize(std::min(k, found.size()));
    return found;
  }

  template <class Stats>
  [[nodiscard]] std::vector<Neighbor> search_impl(std::span<const float> query, std::size_t k,
                                                  std::size_t ef, std::size_t rerank_k,
                                                  Stats& stats, const char* what) const {
    check_search(k, rerank_k, what);
    check_vector(query, params_.dims, what);
    typename ScratchPool<std::vector<float>>::Lease normalized;  // cosine only
    if (params_.metric == Metric::cosine) {
      normalized = query_pool_.borrow();
      std::ranges::copy(query, normalized->begin());
      distance::normalize(*normalized);
      query = *normalized;
    }
    const std::vector<graph::Candidate> found = [&] {
      if (quantized_) {
        return search_codes(query, k, ef, rerank_k, stats);
      }
      if constexpr (std::same_as<Graph, persist::SavedGraph>) {
        if (mapped_) {
          return graph_.search(query, k, ef, mapped_->view(), stats);
        }
      }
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
  // Shared by add(); exclusive for add_batch(), quantize(), save() and memory().
  mutable std::shared_mutex writer_gate_;
  std::mutex admission_;  // guards the next two, and graph_.admit()
  std::unordered_map<std::uint64_t, std::uint32_t> label_to_id_;
  std::size_t next_id_ = 0;  // ids handed out; size() counts the completed ones
  Graph graph_;
  ScratchPool<std::vector<float>> query_pool_;  // normalised queries (cosine)
  std::unique_ptr<Quantized> quantized_;        // set once, by quantize() or from an int8 file
  std::optional<persist::MappedRows> mapped_;   // open_mmap() of an f32 file: instead of vectors_
  std::optional<persist::RowsOrigin>
      rows_origin_;  // if mapped_ or quantized_->raw is an index file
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
