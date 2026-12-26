// Validation helpers shared by every IndexCore, and the explicit IndexCore instantiations.
#include "index_core.hpp"

#include <cmath>
#include <cstdint>
#include <format>
#include <limits>
#include <vector>

#include "vindex/error.hpp"
#include "vindex/matrix.hpp"

namespace vindex::detail {

// Node ids are uint32 and UINT32_MAX is the graph's "no parent" sentinel.
constexpr std::size_t max_capacity = std::numeric_limits<std::uint32_t>::max() - 1;

IndexParams validated(const IndexParams& p) {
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
  return p;
}

IndexMemory planned_memory(const IndexParams& p) {
  // In double: the products of allowed parameters can exceed 64 bits.
  const auto bytes = [](double value) {
    return value < 0x1p63 ? static_cast<std::size_t>(value)
                          : std::numeric_limits<std::size_t>::max();
  };
  constexpr double word = sizeof(std::uint32_t);
  const auto n = static_cast<double>(p.capacity);
  const auto m = static_cast<double>(p.m);
  const double row = std::ceil(static_cast<double>(p.dims) * sizeof(float) / row_alignment) *
                     static_cast<double>(row_alignment);
  // FlatLinkStore: a block and a pointer per slot, and a block of `level` lists for the nodes above
  // layer 0. One node in m is there, and all of them together have n / (m - 1) such lists.
  const double layer0 = n * (((1 + (2 * m)) * word) + sizeof(void*));
  const double upper =
      (n / m * sizeof(std::vector<std::uint32_t>)) + (n / (m - 1) * (1 + m) * word);
  IndexMemory memory;
  memory.f32_heap_bytes = bytes(n * row);
  memory.link_bytes = bytes(layer0 + upper);
  return memory;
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

template class IndexCore<DefaultGraph>;
template class IndexCore<NestedGraph>;
template class IndexCore<UnorderedGraph>;
template class IndexCore<BitsetGraph>;
template class IndexCore<NextPrefetchGraph>;
template class IndexCore<AllPrefetchGraph>;

}  // namespace vindex::detail
