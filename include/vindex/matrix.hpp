#pragma once

// Owning, row-major matrix whose rows start on 64-byte boundaries.
//
// Each row is padded to a multiple of 64 bytes (one cache line), so row(i) is always 64-byte
// aligned and SIMD kernels can use aligned loads. Padding is zero-initialised and never part of
// the span that row(i) returns.

#include <algorithm>
#include <cstddef>
#include <format>
#include <limits>
#include <memory>
#include <span>
#include <type_traits>
#include <utility>

#include "vindex/error.hpp"

namespace vindex {

namespace detail {

/// Alignment (bytes) of the buffer and of every row.
inline constexpr std::size_t row_alignment = 64;

/// Allocates `bytes` bytes aligned to row_alignment and zero-fills them. `bytes` must be a
/// non-zero multiple of row_alignment. Throws std::bad_alloc on failure.
[[nodiscard]] void* allocate_aligned_zeroed(std::size_t bytes);

/// Releases memory returned by allocate_aligned_zeroed. Accepts nullptr.
void deallocate_aligned(void* ptr) noexcept;

struct AlignedDelete {
  void operator()(void* ptr) const noexcept { deallocate_aligned(ptr); }
};

}  // namespace detail

template <class T>
  requires std::is_arithmetic_v<T> && (detail::row_alignment % sizeof(T) == 0)
class Matrix {
 public:
  /// Elements per row_alignment bytes.
  static constexpr std::size_t lane = detail::row_alignment / sizeof(T);

  /// An empty 0 x 0 matrix.
  Matrix() = default;

  /// A zero-filled rows x dims matrix. Throws InvalidArgument if dims == 0 or the size overflows.
  Matrix(std::size_t rows, std::size_t dims) : rows_(rows), dims_(dims) {
    if (dims == 0) {
      throw InvalidArgument("Matrix: dims must be > 0");
    }
    if (dims > std::numeric_limits<std::size_t>::max() - lane) {
      throw InvalidArgument(std::format("Matrix: dims {} is too large", dims));
    }
    stride_ = (dims + lane - 1) / lane * lane;
    if (rows > std::numeric_limits<std::size_t>::max() / sizeof(T) / stride_) {
      throw InvalidArgument(std::format("Matrix: {} x {} overflows size_t", rows, dims));
    }
    if (rows > 0) {
      data_.reset(static_cast<T*>(detail::allocate_aligned_zeroed(rows * stride_ * sizeof(T))));
    }
  }

  Matrix(const Matrix&) = delete;
  Matrix& operator=(const Matrix&) = delete;
  Matrix(Matrix&& other) noexcept
      : data_(std::move(other.data_)),
        rows_(std::exchange(other.rows_, 0)),
        dims_(std::exchange(other.dims_, 0)),
        stride_(std::exchange(other.stride_, 0)) {}
  Matrix& operator=(Matrix&& other) noexcept {
    if (this != &other) {
      data_ = std::move(other.data_);
      rows_ = std::exchange(other.rows_, 0);
      dims_ = std::exchange(other.dims_, 0);
      stride_ = std::exchange(other.stride_, 0);
    }
    return *this;
  }
  ~Matrix() = default;

  /// A deep copy (explicit, because copies of datasets are large).
  [[nodiscard]] Matrix clone() const {
    Matrix out;
    if (dims_ == 0) {
      return out;
    }
    out = Matrix(rows_, dims_);
    std::ranges::copy(data(), out.data().begin());
    return out;
  }

  [[nodiscard]] std::size_t rows() const noexcept { return rows_; }
  [[nodiscard]] std::size_t dims() const noexcept { return dims_; }
  /// Elements between the starts of consecutive rows (dims rounded up to lane).
  [[nodiscard]] std::size_t stride() const noexcept { return stride_; }
  [[nodiscard]] bool empty() const noexcept { return rows_ == 0; }

  /// Row i (dims elements, padding excluded). Throws InvalidArgument if i >= rows().
  [[nodiscard]] std::span<const T> row(std::size_t i) const {
    check_row(i);
    return data().subspan(i * stride_, dims_);
  }
  [[nodiscard]] std::span<T> row(std::size_t i) {
    check_row(i);
    return data().subspan(i * stride_, dims_);
  }

  /// The whole buffer, rows() * stride() elements, padding included.
  [[nodiscard]] std::span<const T> data() const noexcept { return {data_.get(), rows_ * stride_}; }
  [[nodiscard]] std::span<T> data() noexcept { return {data_.get(), rows_ * stride_}; }

 private:
  void check_row(std::size_t i) const {
    if (i >= rows_) {
      throw_bad_row(i);
    }
  }
  // Out of line: with the formatting inside, gcc 15 stops inlining row() into distance loops.
  [[noreturn, gnu::noinline]] void throw_bad_row(std::size_t i) const {
    throw InvalidArgument(std::format("Matrix::row: index {} out of range ({} rows)", i, rows_));
  }

  std::unique_ptr<T, detail::AlignedDelete> data_;  // rows_ * stride_ elements
  std::size_t rows_ = 0;
  std::size_t dims_ = 0;
  std::size_t stride_ = 0;
};

}  // namespace vindex
