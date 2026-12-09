// .fvecs / .ivecs loaders.
//
// Bytes are decoded explicitly as little-endian, field by field, with std::bit_cast; the file
// buffer is never cast to a struct or to float* (ADR 0011). Every row's dimension header is
// checked, not just the first.
#include <algorithm>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <format>
#include <fstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "vindex/data.hpp"
#include "vindex/error.hpp"

namespace vindex {

namespace {

namespace fs = std::filesystem;

constexpr std::size_t word = 4;                 // bytes per header / value
constexpr std::size_t chunk_bytes = 4U << 20U;  // read ~4 MiB at a time

std::uint32_t decode_u32_le(const std::vector<char>& buf, std::size_t at) {
  std::uint32_t v = 0;
  for (std::size_t i = 0; i < word; ++i) {
    v |= static_cast<std::uint32_t>(static_cast<unsigned char>(buf[at + i])) << (8U * i);
  }
  return v;
}

// Opens `path`, validates the shape and returns a rows x dims matrix with every value decoded by
// `decode(bits, row, col, byte_offset)`.
template <class T, class Decode>
Matrix<T> load_vecs(const fs::path& path, std::optional<std::size_t> expected_dims, Decode decode) {
  const std::string name = path.string();

  std::error_code ec;
  const fs::file_status status = fs::status(path, ec);
  if (ec || !fs::exists(status)) {
    throw IoError(
        std::format("{}: cannot open: {}", name, ec ? ec.message() : std::string("no such file")));
  }
  if (!fs::is_regular_file(status)) {
    throw IoError(std::format("{}: not a regular file", name));
  }
  const std::uintmax_t size = fs::file_size(path, ec);
  if (ec) {
    throw IoError(std::format("{}: cannot read size: {}", name, ec.message()));
  }

  std::ifstream in(path, std::ios::binary);
  if (!in) {
    throw IoError(std::format("{}: cannot open for reading: {}", name,
                              std::generic_category().message(errno)));
  }
  if (size == 0) {
    throw FormatError(std::format("{}: empty file", name));
  }
  if (size < word) {
    throw FormatError(std::format(
        "{}: truncated: {} bytes is shorter than the 4-byte dimension header", name, size));
  }

  std::vector<char> header(word);
  in.read(header.data(), static_cast<std::streamsize>(word));
  if (!in) {
    throw IoError(std::format("{}: read failed at byte 0", name));
  }
  const auto first_dim = std::bit_cast<std::int32_t>(decode_u32_le(header, 0));
  if (first_dim <= 0 || std::cmp_greater(first_dim, max_loader_dims)) {
    throw FormatError(std::format("{}: row 0 at byte 0 has invalid dim {} (must be 1..{})", name,
                                  first_dim, max_loader_dims));
  }
  const auto dims = static_cast<std::size_t>(first_dim);
  if (expected_dims && *expected_dims != dims) {
    throw FormatError(
        std::format("{}: row 0 at byte 0 has dim {}, expected {}", name, dims, *expected_dims));
  }

  const std::size_t row_bytes = word * (1 + dims);
  const std::uintmax_t full_rows = size / row_bytes;
  const std::uintmax_t tail = size % row_bytes;

  Matrix<T> out(static_cast<std::size_t>(full_rows), dims);
  const std::size_t rows_per_chunk = std::max<std::size_t>(1, chunk_bytes / row_bytes);
  std::vector<char> buf;

  in.seekg(0);
  for (std::size_t first = 0; first < out.rows(); first += rows_per_chunk) {
    const std::size_t n = std::min(rows_per_chunk, out.rows() - first);
    buf.resize(n * row_bytes);
    in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    if (static_cast<std::size_t>(in.gcount()) != buf.size()) {
      throw FormatError(
          std::format("{}: unexpected end of file at byte {} (file changed while "
                      "reading?)",
                      name, (first * row_bytes) + static_cast<std::size_t>(in.gcount())));
    }
    for (std::size_t r = 0; r < n; ++r) {
      const std::size_t row = first + r;
      const std::size_t at = r * row_bytes;
      const std::size_t file_offset = row * row_bytes;
      const auto dim = std::bit_cast<std::int32_t>(decode_u32_le(buf, at));
      if (dim != first_dim) {
        throw FormatError(std::format("{}: row {} at byte {} has dim {}, expected {}", name, row,
                                      file_offset, dim, dims));
      }
      const std::span<T> dst = out.row(row);
      for (std::size_t c = 0; c < dims; ++c) {
        const std::size_t value_at = at + (word * (1 + c));
        dst[c] = decode(decode_u32_le(buf, value_at), row, c, file_offset + (word * (1 + c)));
      }
    }
  }

  if (tail != 0) {
    throw FormatError(std::format(
        "{}: truncated: {} trailing bytes after row {} (file size {} is not a multiple of the "
        "row size {} = 4 + 4 x {})",
        name, tail, full_rows == 0 ? 0 : full_rows - 1, size, row_bytes, dims));
  }
  return out;
}

}  // namespace

Matrix<float> load_fvecs(const std::filesystem::path& path,
                         std::optional<std::size_t> expected_dims) {
  return load_vecs<float>(path, expected_dims,
                          [](std::uint32_t bits, std::size_t /*row*/, std::size_t /*col*/,
                             std::size_t /*offset*/) { return std::bit_cast<float>(bits); });
}

Matrix<std::uint32_t> load_ivecs(const std::filesystem::path& path,
                                 std::optional<std::size_t> expected_dims) {
  return load_vecs<std::uint32_t>(
      path, expected_dims,
      [&path](std::uint32_t bits, std::size_t row, std::size_t col, std::size_t offset) {
        const auto v = std::bit_cast<std::int32_t>(bits);
        if (v < 0) {
          throw FormatError(std::format("{}: row {} column {} at byte {} has negative value {}",
                                        path.string(), row, col, offset, v));
        }
        return bits;
      });
}

}  // namespace vindex
