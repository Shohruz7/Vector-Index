// The single place the library allocates aligned memory (ADR 0011). The pointer is wrapped in a
// std::unique_ptr by the caller (Matrix) immediately.
#include <cassert>
#include <cstring>
#include <new>

#include "vindex/matrix.hpp"

namespace vindex::detail {

void* allocate_aligned_zeroed(std::size_t bytes) {
  assert(bytes > 0 && bytes % row_alignment == 0);
  // SAFETY: `bytes` is non-zero (asserted; Matrix never allocates for 0 rows), so operator new
  // returns a valid, row_alignment-aligned block of exactly `bytes` bytes or throws; memset
  // writes only within it. The block is released by deallocate_aligned with the same alignment,
  // and the caller (Matrix) wraps the pointer in a std::unique_ptr before anything else runs.
  void* ptr = ::operator new(bytes, std::align_val_t{row_alignment});
  std::memset(ptr, 0, bytes);
  return ptr;
}

void deallocate_aligned(void* ptr) noexcept {
  // SAFETY: ptr is null or came from allocate_aligned_zeroed, which used this same alignment.
  ::operator delete(ptr, std::align_val_t{row_alignment});
}

}  // namespace vindex::detail
