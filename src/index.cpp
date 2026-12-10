#include "vindex/index.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <limits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "distance/distance.hpp"
#include "graph/hnsw.hpp"
#include "index_internal.hpp"
#include "vindex/error.hpp"

namespace vindex {

namespace {

// Node ids are uint32 and UINT32_MAX is the graph's "no parent" sentinel.
constexpr std::size_t max_capacity = std::numeric_limits<std::uint32_t>::max() - 1;

void validate(const IndexParams& p) {
  if (p.dims == 0) {
    throw InvalidArgument("IndexParams.dims must be >= 1");
  }
  if (p.m < 2) {
    throw InvalidArgument(std::format("IndexParams.m must be >= 2 (got {})", p.m));
  }
  if (p.m > std::numeric_limits<std::uint32_t>::max() / 4) {
    throw InvalidArgument(std::format("IndexParams.m is too large (got {})", p.m));
  }
  if (p.ef_construction == 0) {
    throw InvalidArgument("IndexParams.ef_construction must be >= 1");
  }
  if (p.metric != Metric::l2 && p.metric != Metric::inner_product && p.metric != Metric::cosine) {
    throw InvalidArgument(std::format("IndexParams.metric is not a known metric (value {})",
                                      static_cast<int>(p.metric)));
  }
  if (p.capacity == 0 || p.capacity > max_capacity) {
    throw InvalidArgument(
        std::format("IndexParams.capacity must be in [1, {}] (got {})", max_capacity, p.capacity));
  }
  // Layer 0 alone is capacity x (1 + 2M) u32 words: reject sizes that overflow size_t up front
  // (an honest allocation failure still surfaces as std::bad_alloc).
  if (p.capacity >
      std::numeric_limits<std::size_t>::max() / sizeof(std::uint32_t) / (1 + (2 * p.m))) {
    throw InvalidArgument(
        std::format("IndexParams: capacity {} x m {} overflows the link store", p.capacity, p.m));
  }
}

// ||v||^2 <= FLT_MAX / 4 keeps every distance finite: |a.b| <= ||a|| ||b|| <= FLT_MAX / 4 and
// ||a - b||^2 <= (||a|| + ||b||)^2 <= FLT_MAX (Cauchy-Schwarz; partial sums are bounded the same
// way). Finite but larger inputs could overflow to inf or NaN, which breaks the ordering the graph
// relies on.
constexpr double max_norm_sq = static_cast<double>(std::numeric_limits<float>::max()) / 4.0;

void check_vector(std::span<const float> v, std::size_t dims, const char* what) {
  if (v.size() != dims) {
    throw InvalidArgument(
        std::format("{}: vector has {} dims, index has {}", what, v.size(), dims));
  }
  double norm_sq = 0.0;
  for (std::size_t j = 0; j < v.size(); ++j) {
    if (!std::isfinite(v[j])) {
      throw InvalidArgument(std::format("{}: value at dim {} is not finite", what, j));
    }
    norm_sq += static_cast<double>(v[j]) * static_cast<double>(v[j]);
  }
  if (norm_sq > max_norm_sq) {
    throw InvalidArgument(std::format(
        "{}: vector is too large (squared norm {:.3g} > {:.3g}; distances could overflow)", what,
        norm_sq, max_norm_sq));
  }
}

graph::GraphParams graph_params(const IndexParams& p) {
  return {.capacity = p.capacity,
          .m = p.m,
          .m0 = 2 * p.m,
          .ef_construction = p.ef_construction,
          .seed = p.seed,
          .metric = p.metric,
          .child_cap = 0};
}

}  // namespace

struct Index::Impl {
  explicit Impl(const IndexParams& p)
      : params(p), vectors(p.capacity, p.dims), graph(graph_params(p)), scratch(1, p.dims) {
    labels.reserve(p.capacity);
  }

  // Copies q into scratch (normalised for cosine) and returns it; otherwise returns q itself.
  std::span<const float> prepare_query(std::span<const float> q) {
    if (params.metric != Metric::cosine) {
      return q;
    }
    std::ranges::copy(q, scratch.row(0).begin());
    distance::normalize(scratch.row(0));
    return scratch.row(0);
  }

  // Strong guarantee: if this throws, the index is unchanged. The row written is past size(),
  // so it is unused until the insert commits; the graph insert is itself all-or-nothing; the
  // label entry is rolled back; labels.push_back cannot throw (capacity reserved up front).
  void insert_checked(std::span<const float> v, std::uint64_t label) {
    const auto id = static_cast<std::uint32_t>(labels.size());
    const std::span<float> dst = vectors.row(id);
    std::ranges::copy(v, dst.begin());
    if (params.metric == Metric::cosine) {
      distance::normalize(dst);
    }
    label_to_id.emplace(label, id);
    try {
      graph.insert(id, vectors);
    } catch (...) {
      label_to_id.erase(label);
      throw;
    }
    labels.push_back(label);
  }

  IndexParams params;
  Matrix<float> vectors;              // capacity rows; row id = node id
  std::vector<std::uint64_t> labels;  // node id -> label
  std::unordered_map<std::uint64_t, std::uint32_t> label_to_id;
  DefaultGraph graph;
  Matrix<float> scratch;  // normalised query (cosine); single-threaded, like the graph's scratch
};

Index::Index(const IndexParams& params) {
  validate(params);
  impl_ = std::make_unique<Impl>(params);
}

Index::~Index() = default;
Index::Index(Index&&) noexcept = default;
Index& Index::operator=(Index&&) noexcept = default;

void Index::add(std::span<const float> vector, std::uint64_t label) {
  Impl& im = *impl_;
  check_vector(vector, im.params.dims, "Index::add");
  if (im.labels.size() >= im.params.capacity) {
    throw InvalidArgument(
        std::format("Index::add: index is full (capacity {})", im.params.capacity));
  }
  if (label == no_label) {
    throw InvalidArgument("Index::add: label UINT64_MAX is reserved (no_label, used as padding)");
  }
  if (im.label_to_id.contains(label)) {
    throw InvalidArgument(std::format("Index::add: duplicate label {}", label));
  }
  im.insert_checked(vector, label);
}

void Index::add_batch(const Matrix<float>& vectors) {
  Impl& im = *impl_;
  const std::size_t n = vectors.rows();
  if (n == 0) {
    return;
  }
  if (vectors.dims() != im.params.dims) {
    throw InvalidArgument(std::format("Index::add_batch: vectors have {} dims, index has {}",
                                      vectors.dims(), im.params.dims));
  }
  if (n > im.params.capacity - im.labels.size()) {
    throw InvalidArgument(std::format("Index::add_batch: {} vectors do not fit ({} of {} used)", n,
                                      im.labels.size(), im.params.capacity));
  }
  const std::uint64_t first = im.labels.size();
  for (std::size_t i = 0; i < n; ++i) {
    check_vector(vectors.row(i), im.params.dims, "Index::add_batch");
    if (im.label_to_id.contains(first + i)) {
      throw InvalidArgument(
          std::format("Index::add_batch: label {} (row {}) is already used", first + i, i));
    }
  }
  for (std::size_t i = 0; i < n; ++i) {
    im.insert_checked(vectors.row(i), first + i);
  }
}

std::vector<Neighbor> Index::search(std::span<const float> query, std::size_t k,
                                    std::size_t ef) const {
  Impl& im = *impl_;
  if (k == 0) {
    throw InvalidArgument("Index::search: k must be >= 1");
  }
  check_vector(query, im.params.dims, "Index::search");
  const auto found = im.graph.search(im.prepare_query(query), k, ef, im.vectors);
  std::vector<Neighbor> out;
  out.reserve(found.size());
  for (const auto& [d, id] : found) {
    out.push_back({.label = im.labels[id], .distance = d});
  }
  return out;
}

SearchResult Index::search(const Matrix<float>& queries, std::size_t k, std::size_t ef) const {
  if (k == 0) {
    throw InvalidArgument("Index::search: k must be >= 1");
  }
  if (!queries.empty() && queries.dims() != impl_->params.dims) {
    throw InvalidArgument(std::format("Index::search: queries have {} dims, index has {}",
                                      queries.dims(), impl_->params.dims));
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

std::size_t Index::size() const noexcept { return impl_->labels.size(); }
std::size_t Index::capacity() const noexcept { return impl_->params.capacity; }
std::size_t Index::dims() const noexcept { return impl_->params.dims; }
Metric Index::metric() const noexcept { return impl_->params.metric; }
const IndexParams& Index::params() const noexcept { return impl_->params; }

IndexStats Index::stats() const {
  const DefaultGraph& g = impl_->graph;
  IndexStats out;
  out.size = g.size();
  out.parent_fallbacks = g.parent_fallbacks();
  if (out.size == 0) {
    return out;
  }
  out.top_level = g.top_level();
  out.level_counts.assign(out.top_level + 1, 0);
  for (std::size_t id = 0; id < out.size; ++id) {
    ++out.level_counts.at(g.level(static_cast<std::uint32_t>(id)));
  }
  return out;
}

const DefaultGraph& IndexInternals::graph(const Index& index) { return index.impl_->graph; }
const Matrix<float>& IndexInternals::vectors(const Index& index) { return index.impl_->vectors; }
std::uint64_t IndexInternals::label(const Index& index, std::uint32_t id) {
  return index.impl_->labels.at(id);
}

}  // namespace vindex
