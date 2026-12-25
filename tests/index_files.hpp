#pragma once

// Helpers for tests of saved indexes.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "vindex/index.hpp"
#include "vindex/matrix.hpp"

namespace vindex::test {

/// Small integers, so distances are exact on every kernel and ties are common.
inline Matrix<float> small_integers(std::size_t rows, std::size_t dims, unsigned seed,
                                    int spread = 5) {
  std::mt19937 rng(seed);  // NOLINT(cert-msc32-c,cert-msc51-cpp): fixed seed on purpose
  Matrix<float> m(rows, dims);
  for (std::size_t i = 0; i < rows; ++i) {
    for (float& x : m.row(i)) {
      // Not std::uniform_int_distribution, whose results differ between standard libraries.
      x = static_cast<float>(static_cast<int>(rng() % ((2U * static_cast<unsigned>(spread)) + 1)) -
                             spread);
    }
  }
  return m;
}

inline std::vector<std::byte> read_bytes(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  const auto bytes = std::as_bytes(std::span(text));
  return {bytes.begin(), bytes.end()};
}

inline void write_bytes(const std::filesystem::path& path, std::span<const std::byte> bytes) {
  std::string text;
  text.reserve(bytes.size());
  for (const std::byte b : bytes) {
    text.push_back(static_cast<char>(b));
  }
  std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
}

inline bool same(const std::vector<Neighbor>& a, const std::vector<Neighbor>& b) {
  bool equal = a.size() == b.size();
  for (std::size_t i = 0; equal && i < a.size(); ++i) {
    equal = a[i].label == b[i].label && a[i].distance == b[i].distance;
  }
  return equal;
}

/// "" if both indexes report the same parameters and statistics and answer every query the same
/// way, with and without re-ranking; otherwise the first difference.
inline std::string index_diff(const Index& a, const Index& b, const Matrix<float>& queries) {
  const IndexParams& p = a.params();
  const IndexParams& q = b.params();
  if (p.dims != q.dims || p.metric != q.metric || p.m != q.m ||
      p.ef_construction != q.ef_construction || p.capacity != q.capacity || p.seed != q.seed) {
    return "params differ";
  }
  const IndexStats s = a.stats();
  const IndexStats t = b.stats();
  if (a.size() != b.size() || a.removed() != b.removed() || a.quantized() != b.quantized() ||
      s.size != t.size || s.top_level != t.top_level || s.parent_fallbacks != t.parent_fallbacks ||
      s.level_counts != t.level_counts) {
    return "size, encoding or stats differ";
  }
  for (std::size_t i = 0; i < queries.rows(); ++i) {
    for (const std::size_t rerank_k : {std::size_t{0}, std::size_t{20}}) {
      if (rerank_k != 0 && !a.quantized()) {
        continue;
      }
      for (const std::size_t ef : {std::size_t{1}, std::size_t{30}, std::size_t{1000}}) {
        if (!same(a.search(queries.row(i), 10, ef, rerank_k),
                  b.search(queries.row(i), 10, ef, rerank_k))) {
          return "query " + std::to_string(i) + ": results differ at ef " + std::to_string(ef);
        }
      }
    }
  }
  return {};
}

}  // namespace vindex::test
