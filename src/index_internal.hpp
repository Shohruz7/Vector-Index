#pragma once

// Internal access to an Index's graph and stored vectors, for invariant tests and stats.
// Not installed; not part of the public API.

#include "graph/hnsw.hpp"
#include "vindex/index.hpp"

namespace vindex {

using DefaultGraph = graph::HnswGraph<graph::FlatLinkStore, graph::GenerationVisited>;

struct IndexInternals {
  [[nodiscard]] static const DefaultGraph& graph(const Index& index);
  /// Stored vectors (normalised for cosine); row id = graph node id.
  [[nodiscard]] static const Matrix<float>& vectors(const Index& index);
  /// Label of graph node id.
  [[nodiscard]] static std::uint64_t label(const Index& index, std::uint32_t id);
};

}  // namespace vindex
