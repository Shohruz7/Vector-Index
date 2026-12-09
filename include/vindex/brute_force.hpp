#pragma once

// Exact k-nearest-neighbour search: the oracle every approximate index is checked against.

#include <cstddef>
#include <cstdint>

#include "vindex/matrix.hpp"
#include "vindex/metric.hpp"

namespace vindex {

/// Row q holds the k nearest base rows to query q, closest first.
struct KnnResult {
  Matrix<std::uint32_t> ids;  // queries.rows() x k
  Matrix<float> distances;    // queries.rows() x k, "smaller is closer" (see Metric)
};

/// Exact k-NN of every query row against every base row.
///
/// Ties are broken by the smaller base id, so the result is fully deterministic and identical for
/// any `threads`. Queries are split into contiguous chunks, one std::jthread per chunk. For
/// Metric::cosine, normalised copies of base and queries are made internally. NaN distances rank
/// last.
///
/// Throws InvalidArgument if threads == 0, k == 0, k > base.rows(), base has more than 2^32 - 1
/// rows, or base and queries differ in dims.
[[nodiscard]] KnnResult brute_force_knn(const Matrix<float>& base, const Matrix<float>& queries,
                                        std::size_t k, Metric metric, std::size_t threads = 1);

}  // namespace vindex
