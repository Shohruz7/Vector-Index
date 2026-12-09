#pragma once

#include <cstddef>
#include <cstdint>

#include "vindex/matrix.hpp"

namespace vindex {

/// recall@k: mean over queries of |first k of results[q] ∩ first k of ground_truth[q]| / k.
/// Duplicate ids within a row count once.
///
/// Throws InvalidArgument if k == 0, k exceeds the width (dims) of either matrix, the row counts
/// differ, or ground_truth has no rows.
[[nodiscard]] double recall_at_k(const Matrix<std::uint32_t>& results,
                                 const Matrix<std::uint32_t>& ground_truth, std::size_t k);

}  // namespace vindex
