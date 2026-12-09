#pragma once

// The public HNSW index (SPEC §5). Single-threaded in M2: one Index must not be used from two
// threads at once, not even for two searches (search reuses per-index scratch; M6 lifts this).

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <vector>

#include "vindex/matrix.hpp"
#include "vindex/metric.hpp"

namespace vindex {

struct IndexParams {
  std::size_t dims = 0;  // required, >= 1
  Metric metric = Metric::l2;
  std::size_t m = 16;                 // max links per node on upper layers (layer 0: 2M); >= 2
  std::size_t ef_construction = 200;  // candidate list size while inserting; >= 1
  std::size_t capacity = 0;           // max number of vectors; >= 1, < 2^32 - 1
  std::uint64_t seed = 100;           // level generator seed: same seed + same inserts = same graph
};

/// Label used to pad batch results when the index holds fewer than k vectors.
inline constexpr std::uint64_t no_label = std::numeric_limits<std::uint64_t>::max();

struct Neighbor {
  std::uint64_t label = no_label;
  float distance = 0.0F;  // smaller is closer (squared L2; -dot; 1 - cosine)
};

/// Batch search output: one row per query, k columns, closest first. When the index holds fewer
/// than k vectors, the tail of each row is padded with no_label and +infinity.
struct SearchResult {
  Matrix<std::uint64_t> labels;
  Matrix<float> distances;
};

class Index {
 public:
  /// Throws InvalidArgument (naming the field) if a parameter is out of range.
  explicit Index(const IndexParams& params);
  ~Index();
  /// A moved-from Index may only be destroyed or assigned to.
  Index(Index&&) noexcept;
  Index& operator=(Index&&) noexcept;
  Index(const Index&) = delete;
  Index& operator=(const Index&) = delete;

  /// Adds one vector under a caller-chosen label. With Metric::cosine the stored copy is
  /// normalised. Throws InvalidArgument on a dims mismatch, a non-finite value, a duplicate
  /// label, or a full index; the index is unchanged when it throws.
  void add(std::span<const float> vector, std::uint64_t label);

  /// Adds every row of `vectors` with labels size(), size() + 1, ... (in row order). All checks
  /// run before the first insert, so on InvalidArgument nothing was added.
  void add_batch(const Matrix<float>& vectors);

  /// The min(k, size()) nearest vectors to `query`, closest first; ties break by insertion order.
  /// Searches layer 0 with max(ef, k). Throws InvalidArgument if k == 0, on a dims mismatch, or
  /// on a non-finite value.
  [[nodiscard]] std::vector<Neighbor> search(std::span<const float> query, std::size_t k,
                                             std::size_t ef) const;

  /// search() for every row of `queries` (see SearchResult for padding).
  [[nodiscard]] SearchResult search(const Matrix<float>& queries, std::size_t k,
                                    std::size_t ef) const;

  [[nodiscard]] std::size_t size() const noexcept;
  [[nodiscard]] std::size_t capacity() const noexcept;
  [[nodiscard]] std::size_t dims() const noexcept;
  [[nodiscard]] Metric metric() const noexcept;
  [[nodiscard]] const IndexParams& params() const noexcept;

 private:
  struct Impl;
  friend struct IndexInternals;  // read-only graph access for tests (src/index_internal.hpp)
  std::unique_ptr<Impl> impl_;
};

}  // namespace vindex
