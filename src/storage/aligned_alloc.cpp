// The single place the library allocates aligned memory (ADR 0011). The pointer is wrapped in a
// std::unique_ptr by the caller (Matrix) immediately.
#include <cassert>
#include <cstring>
#include <new>

#include "vindex/matrix.hpp"

namespace vindex::detail {

void* allocate_aligned_zeroed(std::size_t bytes) {
  assert(bytes > 0 && bytes % row_alignment == 0);
  void* ptr = ::operator new(bytes, std::align_val_t{row_alignment});
  std::memset(ptr, 0, bytes);
  return ptr;
}

void deallocate_aligned(void* ptr) noexcept {
  ::operator delete(ptr, std::align_val_t{row_alignment});
}

}  // namespace vindex::detail
