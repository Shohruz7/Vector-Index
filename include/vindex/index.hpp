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
                                      // (on the same distance kernel and build, ADR 0002)
};

/// Label used to pad batch results when the index holds fewer than k vectors. Reserved: add()
/// rejects it.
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

/// Build-time counters (Index::stats). Computed from state the index keeps anyway, so search pays
/// nothing for them.
struct IndexStats {
  std::size_t size = 0;
  std::size_t top_level = 0;  // 0 for an empty index
  /// Inserts whose parent came from the full-scan fallback instead of the candidate list
  /// (ADR 0012); each one cost an O(size * dims) scan.
  std::size_t parent_fallbacks = 0;
  /// level_counts[l] = number of vectors whose top layer is l; sums to size.
  std::vector<std::size_t> level_counts;
};

/// The work one search did (Index::search_with_stats). Counted per call and returned, never stored
/// on the index.
struct SearchStats {
  std::size_t distance_computations = 0;  // every distance computed, on every layer
  std::size_t visited = 0;                // nodes newly visited on layer 0 (entry point included)
  /// Neighbour lists scanned, per layer: greedy steps on upper layers, expanded candidates on
  /// layer 0. Size top_level + 1 (1 for an empty index).
  std::vector<std::size_t> hops_per_layer;
};

struct SearchWithStats {
  std::vector<Neighbor> neighbors;  // exactly what search() returns
  SearchStats stats;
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
  /// normalised. Throws InvalidArgument on a dims mismatch, a non-finite value, a vector whose
  /// squared norm exceeds FLT_MAX / 4 (distances could overflow), a duplicate label, the reserved
  /// label no_label, or a full index. Whatever it throws (std::bad_alloc included), the index is
  /// unchanged.
  void add(std::span<const float> vector, std::uint64_t label);

  /// Adds every row of `vectors` with labels size(), size() + 1, ... (in row order). All checks
  /// run before the first insert, so on InvalidArgument nothing was added.
  void add_batch(const Matrix<float>& vectors);

  /// The min(k, size()) nearest vectors to `query`, closest first; ties break by insertion order.
  /// Searches layer 0 with max(ef, k). Throws InvalidArgument if k == 0, on a dims mismatch, or
  /// on a value add() would reject. `const`, but NOT safe to call concurrently (it reuses
  /// per-index scratch; see the top of this file).
  [[nodiscard]] std::vector<Neighbor> search(std::span<const float> query, std::size_t k,
                                             std::size_t ef) const;

  /// search(), plus the work it did. Same arguments, checks, errors and results as search(); the
  /// counting is compiled only into this call, so plain search() pays nothing for it. Not safe to
  /// call concurrently (same reason as search()).
  [[nodiscard]] SearchWithStats search_with_stats(std::span<const float> query, std::size_t k,
                                                  std::size_t ef) const;

  /// search() for every row of `queries` (see SearchResult for padding). Not concurrent-safe.
  [[nodiscard]] SearchResult search(const Matrix<float>& queries, std::size_t k,
                                    std::size_t ef) const;

  [[nodiscard]] std::size_t size() const noexcept;
  [[nodiscard]] std::size_t capacity() const noexcept;
  [[nodiscard]] std::size_t dims() const noexcept;
  [[nodiscard]] Metric metric() const noexcept;
  [[nodiscard]] const IndexParams& params() const noexcept;
  /// O(size()) to compute (the level histogram); call it between builds and searches, not in a
  /// hot loop.
  [[nodiscard]] IndexStats stats() const;

 private:
  struct Impl;
  friend struct IndexInternals;  // read-only graph access for tests (src/index_internal.hpp)
  std::unique_ptr<Impl> impl_;
};

}  // namespace vindex
