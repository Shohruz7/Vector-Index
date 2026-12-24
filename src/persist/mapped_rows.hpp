#pragma once

// A read-only mapped copy of a matrix's rows (ADR 0004): where the f32 vectors live after
// quantize(), so re-ranking can read them without keeping them on the heap. Scratch storage for one
// process, not the on-disk index format (M8).

#include <sys/types.h>

#include <cstddef>
#include <filesystem>
#include <memory>
#include <span>

#include "vindex/matrix.hpp"

namespace vindex::persist {

/// unique_ptr's deleter for a mapping of `bytes` bytes. (Not nested in MappedRows: a nested type
/// with a default member initializer is not default-constructible until its outer class is
/// complete.)
struct Unmap {
  std::size_t bytes = 0;
  void operator()(const float* data) const noexcept;
};

class MappedRows {
 public:
  MappedRows() = default;

  /// Writes rows [0, count) of `rows` to a new file at `path`, syncs it, maps it read-only and
  /// unlinks it, so it uses disk only until the returned object is destroyed. Rows keep the
  /// matrix's padded layout. Precondition (asserted): 0 < count <= rows.rows().
  ///
  /// Throws IoError (naming the path) if the path already exists or anything fails; no file this
  /// call created is left behind, and nothing stays mapped. A later disk read error in row() is a
  /// SIGBUS, not an exception.
  [[nodiscard]] static MappedRows spill(const std::filesystem::path& path,
                                        const Matrix<float>& rows, std::size_t count);

  /// Row i (dims elements). Precondition (asserted): i < rows().
  [[nodiscard]] std::span<const float> row(std::size_t i) const noexcept;
  [[nodiscard]] std::size_t rows() const noexcept { return data_ ? rows_ : 0; }
  /// Bytes mapped, padding included.
  [[nodiscard]] std::size_t size_bytes() const noexcept {
    return data_ ? data_.get_deleter().bytes : 0;
  }

 private:
  std::unique_ptr<const float, Unmap> data_;
  std::size_t rows_ = 0;
  std::size_t dims_ = 0;
  std::size_t stride_ = 0;
};

namespace detail {

using WriteFn = ssize_t (*)(int fd, const void* data, std::size_t size);

/// Writes all of `bytes` with `write`: resumes partial writes, retries EINTR, treats a return of 0
/// as a failure, and passes at most 1 GiB per call (macOS rejects more than INT_MAX). Throws
/// IoError naming `path`. `write` is a parameter so tests can inject failures.
void write_all(int fd, std::span<const std::byte> bytes, const std::filesystem::path& path,
               WriteFn write);

}  // namespace detail

}  // namespace vindex::persist
