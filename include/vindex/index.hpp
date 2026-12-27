#pragma once

// The public HNSW index (SPEC §5). Any number of threads may use one Index at once,
// in any mix of calls: searches never wait for writers, add() and remove() calls run side by side,
// and add_batch() waits for other writers and keeps them out until it returns (ADR 0003). Threads
// that call add() without a pause can keep add_batch() waiting. Only quantize(), moving, assigning
// and destroying an Index need it to be unused.
//
// Once built, an Index can be quantized (ADR 0004): searches then walk int8 codes and can re-rank
// with exact f32 distances, and the index becomes read-only.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <span>
#include <vector>

#include "vindex/filter.hpp"
#include "vindex/matrix.hpp"
#include "vindex/metric.hpp"

namespace vindex {

struct IndexParams {
  std::size_t dims = 0;  // required, >= 1
  Metric metric = Metric::l2;
  std::size_t m = 16;                 // max links per node on upper layers (layer 0: 2M); >= 2
  std::size_t ef_construction = 200;  // candidate list size while inserting; >= 1
  std::size_t capacity = 0;           // max number of vectors; >= 1, < 2^32 - 1
  std::uint64_t seed = 100;           // level generator seed: same seed + same inserts from one
                                      // thread = same graph (on the same distance kernel and
                                      // build, ADR 0002)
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
  std::size_t top_level = 0;  // of the graph, removed vectors included; 0 if it has none
  /// Inserts whose parent came from the full-scan fallback instead of the candidate list
  /// (ADR 0012); each one cost an O(size * dims) scan.
  std::size_t parent_fallbacks = 0;
  /// level_counts[l] = number of vectors whose top layer is l, removed ones included, since they
  /// stay in the graph; sums to size + removed().
  std::vector<std::size_t> level_counts;
  /// Links per vector on layer 0, on average, removed vectors included; 0 if there are none.
  double mean_degree = 0;
};

/// The work one search did (Index::search_with_stats). Counted per call and returned, never stored
/// on the index.
struct SearchStats {
  std::size_t distance_computations = 0;  // every distance computed, on every layer
  std::size_t visited = 0;                // nodes newly visited on layer 0 (entry point included)
  /// Neighbour lists scanned, per layer: greedy steps on upper layers, expanded candidates on
  /// layer 0. Size top_level + 1 (1 for an empty index).
  std::vector<std::size_t> hops_per_layer;
  /// Exact f32 distances computed to re-rank (quantized index, rerank_k > 0). Not counted in
  /// distance_computations, which are the graph's own.
  std::size_t rerank_distances = 0;
};

/// Bytes held by an Index's main components (Index::memory). Not included: tags, labels, the label
/// map, the marks of removed vectors, the graph's tree and level arrays, and search scratch.
struct IndexMemory {
  std::size_t f32_heap_bytes = 0;  // capacity x padded row; 0 if the vectors are in a file
  std::size_t f32_file_bytes = 0;  // mapped from a file: quantized, or from open_mmap()
  std::size_t code_bytes = 0;      // (size + removed) x padded int8 row; 0 before quantize()
  std::size_t link_bytes = 0;      // neighbour lists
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
  /// unchanged; only if it runs out of memory while other add() calls are running may it use up
  /// one slot of capacity. A label counts as taken while its own add() is still running.
  void add(std::span<const float> vector, std::uint64_t label);
  /// The same for a vector with tags, which search_filtered() can ask for. They can't be changed or
  /// read back later: remove the vector and add it again.
  void add(std::span<const float> vector, std::uint64_t label, std::span<const Tag> tags);

  /// Adds every row of `vectors` with labels n, n + 1, ... (in row order), where n is size() +
  /// removed(). After compacted(), those labels can be in use: then this throws. All checks
  /// run before the first insert, so on InvalidArgument nothing was added. On any other exception
  /// (out of memory, or a thread that can't start), the rows inserted so far stay. With one thread
  /// those are the first rows; with more they can be any of them, so labels may have gaps. To
  /// finish the batch, add() each row with the label it would have had (n plus
  /// its row number) and ignore the duplicate-label errors.
  ///
  /// With threads > 1 the calling thread and threads - 1 others share the work. The graph then
  /// depends on their timing, so it differs from run to run.
  void add_batch(const Matrix<float>& vectors, std::size_t threads = 1);
  /// The same with tags: tags[i] are those of row i. Throws InvalidArgument, with nothing added, if
  /// there isn't exactly one list per row.
  void add_batch(const Matrix<float>& vectors, std::span<const std::vector<Tag>> tags,
                 std::size_t threads = 1);

  /// Removes the vector with this label. Returns false, and changes nothing, if there is none, or
  /// if the add() that inserts it has not got far enough yet. No search that starts afterwards
  /// returns the vector, and its label can be used again at once.
  ///
  /// The vector is only marked (ADR 0005). It keeps its slot of capacity, and searches still pass
  /// through it, so many removed vectors make searches slower: see compacted().
  ///
  /// Throws InvalidArgument if the index is quantized or from open_mmap(), which are read-only.
  bool remove(std::uint64_t label);

  /// A new index with the same parameters and only the vectors that were not removed, under their
  /// labels. This is a full build, and needs the memory of a second index. With one thread the
  /// result is the index you get by adding only those vectors, in the same order.
  ///
  /// This index doesn't change, and searches on it continue. Writers wait, and then still write to
  /// *this* index: hold them back, or repeat their writes, until the new index has replaced it.
  ///
  /// Throws InvalidArgument (threads == 0, or a read-only index), std::bad_alloc, or
  /// std::system_error if a thread can't start.
  [[nodiscard]] Index compacted(std::size_t threads = 1) const;

  /// The min(k, size()) nearest vectors to `query`, closest first; ties break by insertion order
  /// (in a parallel batch, the order in which the threads took the rows).
  /// Searches layer 0 with max(ef, k). Throws InvalidArgument if k == 0, on a dims mismatch, or
  /// on a value add() would reject. While inserts run, a vector still being inserted may
  /// or may not be returned, and a finished one may be missed for a moment; whatever is returned is
  /// complete and its distance correct. If a result is removed meanwhile, the search runs again.
  [[nodiscard]] std::vector<Neighbor> search(std::span<const float> query, std::size_t k,
                                             std::size_t ef) const;

  /// search(), plus the work it did. Same arguments, checks, errors and results as search(); the
  /// counting is compiled only into this call, so plain search() pays nothing for it. Behaves as
  /// search() while inserts run.
  [[nodiscard]] SearchWithStats search_with_stats(std::span<const float> query, std::size_t k,
                                                  std::size_t ef) const;

  /// search() for every row of `queries` (see SearchResult for padding). Runs on the
  /// calling thread.
  [[nodiscard]] SearchResult search(const Matrix<float>& queries, std::size_t k,
                                    std::size_t ef) const;

  /// Converts a built index to int8 (ADR 0004): learns one scale from the stored vectors, encodes
  /// them, writes the f32 vectors to a new file at `path`, maps it read-only and frees them from
  /// the heap. The file is unlinked before this returns: it leaves the directory at once but uses
  /// disk until the Index is destroyed. Don't choose a directory kept in RAM (/tmp on some
  /// Linux systems), which would save nothing. Needs the index to be otherwise unused, like a move.
  ///
  /// Afterwards add(), add_batch(), remove() and compacted() throw InvalidArgument, and searches
  /// use the codes: see the rerank_k overloads. Vectors removed before stay removed. Peak memory
  /// rises by the codes while this runs.
  ///
  /// Throws InvalidArgument (empty index, already quantized, more than 33286 dims), IoError (the
  /// path exists, or the file can't be written or mapped) or std::bad_alloc. Whatever it throws,
  /// the index is unchanged.
  void quantize(const std::filesystem::path& path);
  [[nodiscard]] bool quantized() const noexcept;

  /// search() with a re-rank depth. On a quantized index the codes are searched with
  /// max(ef, k, rerank_k); with rerank_k > 0 the best rerank_k are then recomputed in f32, so the
  /// returned distances are exact. With rerank_k == 0 (and in the overloads above) they are
  /// approximate. 5 * k is a good depth.
  ///
  /// Also throws InvalidArgument if 0 < rerank_k < k, or rerank_k > 0 on an index that is not
  /// quantized.
  [[nodiscard]] std::vector<Neighbor> search(std::span<const float> query, std::size_t k,
                                             std::size_t ef, std::size_t rerank_k) const;
  [[nodiscard]] SearchResult search(const Matrix<float>& queries, std::size_t k, std::size_t ef,
                                    std::size_t rerank_k) const;
  [[nodiscard]] SearchWithStats search_with_stats(std::span<const float> query, std::size_t k,
                                                  std::size_t ef, std::size_t rerank_k) const;

  /// Writes the index to one file (ADR 0007), replacing what is at `path` all at once: a crash or
  /// a power cut leaves the old file or the new one, never a mix. Writes `<path>.tmp` first, so the
  /// disk needs room for both; a .tmp left behind by a crash is replaced by the next save().
  /// Searches continue meanwhile, and writers wait. A quantized index saves its codes and its f32
  /// vectors.
  ///
  /// Don't run two saves to the same path at once. A symlink at `path` is replaced, not followed.
  ///
  /// Throws IoError, std::bad_alloc, or FormatError if this index keeps its f32 vectors in a file
  /// (open_mmap(), or load() of a quantized index) and they no longer match that file's checksum.
  /// The old file is then unchanged, unless the message says that the directory sync failed: the
  /// new file is then in place, but a power cut may undo that.
  void save(const std::filesystem::path& path) const;

  /// Reads an index that save() wrote and checks all of it: checksums, and everything searches and
  /// inserts rely on. An f32 index accepts inserts again; built on one thread, it grows into the
  /// same graph as if it had never been saved. A quantized index stays read-only and keeps its f32
  /// vectors mapped from the file, like after quantize().
  ///
  /// Other programs must not change the file while this runs or while a quantized index from it
  /// exists (replacing it, as save() does, is fine): a shortened file or a disk read error ends the
  /// process with SIGBUS.
  ///
  /// Throws IoError, FormatError (not an index, damaged, or from a newer version; names the path
  /// and the section) or std::bad_alloc.
  [[nodiscard]] static Index load(const std::filesystem::path& path);

  /// load(), but the f32 vectors, most of the file, stay in the file and are neither read nor
  /// checked: the operating system reads each one when a search first needs it. So this returns
  /// sooner and uses less memory, and the first searches are slower. Everything else is read and
  /// checked as in load(), and undamaged files give the same results.
  ///
  /// If the f32 vectors in the file are damaged, searches may return wrong neighbours and
  /// distances (never NaN), and save() throws. load() checks a file completely.
  ///
  /// The index is read-only: add(), add_batch(), remove(), compacted() and quantize() throw
  /// InvalidArgument. As with a
  /// quantized index from load(), other programs must not change the file while the index exists;
  /// replacing it is fine.
  ///
  /// Throws what load() throws.
  [[nodiscard]] static Index open_mmap(const std::filesystem::path& path);

  /// Can run beside every other call but quantize(), and doesn't wait for any.
  [[nodiscard]] IndexMemory memory() const;

  /// The k nearest vectors that match `filter`, like search() with the same arguments. If no other
  /// thread changes the index, it returns k of them, or all if fewer match, whatever ef is.
  ///
  /// It either walks the graph or computes the distance to every match, whichever should need fewer
  /// distances (ADR 0006); the second is exact. Unlike search(), it waits for a moment while an
  /// add() stores tags, and allocates a bit per vector of capacity. Throws what search() throws.
  [[nodiscard]] std::vector<Neighbor> search_filtered(std::span<const float> query, std::size_t k,
                                                      std::size_t ef, const Filter& filter,
                                                      std::size_t rerank_k = 0) const;
  /// The same, with the work it did. If it gave up on the graph, both parts are counted.
  /// `visited` and `hops_per_layer` count the graph only.
  [[nodiscard]] SearchWithStats search_filtered_with_stats(std::span<const float> query,
                                                           std::size_t k, std::size_t ef,
                                                           const Filter& filter,
                                                           std::size_t rerank_k = 0) const;

  /// Vectors that searches can return: not the removed ones.
  [[nodiscard]] std::size_t size() const noexcept;
  /// Removed vectors, which still use capacity. 0 in a new or compacted index.
  [[nodiscard]] std::size_t removed() const noexcept;
  [[nodiscard]] std::size_t capacity() const noexcept;
  [[nodiscard]] std::size_t dims() const noexcept;
  [[nodiscard]] Metric metric() const noexcept;
  [[nodiscard]] const IndexParams& params() const noexcept;
  /// During inserts, counts the vectors whose links are complete enough to be found.
  /// O(size()) to compute (the level histogram); call it between builds and searches, not in a
  /// hot loop.
  [[nodiscard]] IndexStats stats() const;

 private:
  struct Impl;
  explicit Index(std::unique_ptr<Impl> impl) noexcept;
  friend struct IndexInternals;  // read-only graph access for tests (src/index_internal.hpp)
  std::unique_ptr<Impl> impl_;
};

}  // namespace vindex
