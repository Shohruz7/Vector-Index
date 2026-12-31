#pragma once

// Software prefetch of one stored vector (M4, SPEC §6.1). Lives in src/distance/ because it
// takes a raw pointer and calls a compiler builtin (AGENTS.md); src/graph/policies.hpp uses it.

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>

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

/// The same for other row sources (the mapped rows of an index file).
template <class Rows>
void prefetch_row(const Rows& vectors, std::uint32_t id) noexcept {
  // SAFETY: as above; row() returns a span inside the mapping, and a prefetch of a page that is
  // not in memory does nothing (no fault, no disk read).
  __builtin_prefetch(vectors.row(id).data());
}

/// prefetch_row() for every id in `ids`. The address and stride are read once, not once per id.
template <class T>
void prefetch_rows(const Matrix<T>& vectors, const auto& ids) noexcept {
  const std::span<const T> all = vectors.data();
  const std::size_t stride = vectors.stride();
  for (const std::uint32_t id : ids) {
    assert(id < vectors.rows());
    // SAFETY: as in prefetch_row(): id < rows(), so the address lies inside the allocation, and it
    // goes only to __builtin_prefetch, which never dereferences it.
    __builtin_prefetch(all.subspan(id * stride).data());
  }
}

template <class Rows>
void prefetch_rows(const Rows& vectors, const auto& ids) noexcept {
  for (const std::uint32_t id : ids) {
    prefetch_row(vectors, id);
  }
}

}  // namespace vindex::distance
