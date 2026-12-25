#pragma once

// Read-only f32 rows in a mapped file (ADR 0004), so that re-ranking can read them without keeping
// them on the heap: either the scratch file quantize() writes, or the rows of a saved index (ADR
// 0007).

#include <cassert>
#include <cstddef>
#include <filesystem>
#include <span>

#include "persist/posix_file.hpp"
#include "vindex/matrix.hpp"

namespace vindex::persist {

/// The rows of a MappedRows for the graph's search (a graph::RowSource). Nothing has checked their
/// values, so the search has to expect a NaN distance. Valid while the MappedRows is.
struct RowView {
  static constexpr bool unchecked = true;

  std::span<const float> data;  // padding included
  std::size_t stride = 0;
  std::size_t dims = 0;

  /// Precondition (asserted): row i exists.
  [[nodiscard]] std::span<const float> row(std::size_t i) const noexcept {
    assert((i + 1) * stride <= data.size());
    return data.subspan(i * stride, dims);
  }
};

class MappedRows {
 public:
  MappedRows() = default;

  /// `rows` rows of `dims` floats, padded as in Matrix, starting `offset` bytes into `file`.
  /// Preconditions (asserted): offset is a multiple of 64 and the rows lie inside the mapping.
  MappedRows(Mapping file, std::size_t offset, std::size_t rows, std::size_t dims);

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
  [[nodiscard]] RowView view() const noexcept {
    return {.data = data(), .stride = stride_, .dims = dims_};
  }
  /// Every row, padding included.
  [[nodiscard]] std::span<const float> data() const noexcept;
  [[nodiscard]] std::size_t rows() const noexcept { return file_ ? rows_ : 0; }
  /// Bytes of the rows, padding included.
  [[nodiscard]] std::size_t size_bytes() const noexcept { return data().size_bytes(); }

 private:
  Mapping file_;
  std::size_t offset_ = 0;
  std::size_t rows_ = 0;
  std::size_t dims_ = 0;
  std::size_t stride_ = 0;
};

}  // namespace vindex::persist
