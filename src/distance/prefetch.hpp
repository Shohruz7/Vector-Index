#pragma once

// Software prefetch of one stored vector (M4, SPEC §6.1). Lives in src/distance/ because it
// takes a raw pointer and calls a compiler builtin (AGENTS.md); src/graph/policies.hpp uses it.

#include <cassert>
#include <cstdint>

#include "vindex/matrix.hpp"

namespace vindex::distance {

/// Asks the CPU to start loading the first cache line of row `id` (a hint: it never changes
/// results). Rows are 64-byte aligned, so that line is the start of the vector; the hardware
/// prefetcher follows the rest of the row.
template <class T>
void prefetch_row(const Matrix<T>& vectors, std::uint32_t id) noexcept {
  assert(id < vectors.rows());
  // SAFETY: callers pass neighbour ids, which are < the graph's size <= vectors.rows(), so the
  // subspan [id * stride, id * stride + dims) lies inside the matrix's allocation (std::span
  // checks it in debug builds). The pointer goes only to __builtin_prefetch, which is a hint:
  // it never dereferences, cannot fault, and keeps nothing after this call.
  __builtin_prefetch(vectors.data().subspan(id * vectors.stride(), vectors.dims()).data());
}

}  // namespace vindex::distance
