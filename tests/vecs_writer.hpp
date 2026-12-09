#pragma once

// Test helper: writes a Matrix as .fvecs / .ivecs (little-endian, field by field).

#include <bit>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <vector>

#include "vindex/matrix.hpp"

namespace vindex::test {

inline void put_u32(std::vector<char>& out, std::uint32_t v) {
  for (unsigned i = 0; i < 4; ++i) {
    out.push_back(static_cast<char>(static_cast<unsigned char>((v >> (8U * i)) & 0xFFU)));
  }
}

template <class T>
void write_vecs(const std::filesystem::path& path, const Matrix<T>& m) {
  std::vector<char> bytes;
  for (std::size_t i = 0; i < m.rows(); ++i) {
    put_u32(bytes, static_cast<std::uint32_t>(m.dims()));
    for (const T v : m.row(i)) {
      put_u32(bytes, std::bit_cast<std::uint32_t>(v));
    }
  }
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

}  // namespace vindex::test
