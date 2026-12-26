#pragma once

// Reading and writing an index file (ADR 0007). Used through Index::save and Index::load.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "filter/tag_index.hpp"
#include "graph/hnsw.hpp"
#include "persist/format.hpp"
#include "persist/mapped_rows.hpp"
#include "persist/posix_file.hpp"
#include "vindex/index.hpp"

namespace vindex::persist {

/// The only graph that can be saved: the default one, not the ablation variants.
using SavedGraph = graph::HnswGraph<graph::FlatLinkStore, graph::GenerationVisited>;

/// The index file that mapped rows came from.
struct RowsOrigin {
  std::string name;
  std::uint32_t crc = 0;  // of its f32 rows, from its section table
};

/// What write_index() saves: `count` ids, of which those not linked in `graph` are gaps.
struct IndexImage {
  IndexParams params;
  const SavedGraph* graph = nullptr;
  std::size_t count = 0;
  std::span<const float> rows;                      // count padded rows
  std::span<const std::int8_t> codes;               // count padded rows; empty for an f32 index
  float scale = 0.0F;                               // 0 for an f32 index
  double offset = 0.0;                              // 0 for an f32 index
  std::span<const std::uint64_t> labels;            // at least count; a gap's label is ignored
  std::vector<std::uint64_t> tombstones;            // bit id % 64 of word id / 64; may be shorter
  const filter::TagIndex* tags = nullptr;           // null: no tags
  std::optional<RowsOrigin> origin = std::nullopt;  // if `rows` are mapped from an index file
};

/// Replaces the file at `path` atomically (AtomicFile). The index must not change meanwhile. Throws
/// FormatError, with `path` unchanged, if the rows no longer match the checksum of their origin:
/// a new checksum would hide the damage.
void write_index(const std::filesystem::path& path, const IndexImage& index,
                 const FileOps& ops = posix_ops);

/// What IndexFile does with the f32 rows: check their CRC and values, or leave them unread.
enum class RowCheck : bool { skip, full };

/// A mapped index file that passed every check of ADR 0007 except that live labels are unique (and,
/// with RowCheck::skip, those on the f32 rows), so its accessors can be used without checking
/// anything again. Other programs must not change the file
/// while this exists.
class IndexFile {
 public:
  /// Throws IoError, or FormatError naming the path and the section.
  explicit IndexFile(const std::filesystem::path& path, RowCheck row_check = RowCheck::full);

  [[nodiscard]] const std::string& name() const noexcept { return name_; }
  [[nodiscard]] const Header& header() const noexcept { return header_; }
  [[nodiscard]] RowCheck row_check() const noexcept { return row_check_; }
  [[nodiscard]] RowsOrigin origin() const {
    return {.name = name_, .crc = header_.section(SectionId::vectors).crc};
  }

  /// Every f32 row / code, padding included.
  [[nodiscard]] std::span<const float> rows() const;
  [[nodiscard]] std::span<const std::int8_t> codes() const;
  [[nodiscard]] std::uint64_t label(std::uint32_t id) const;

  // What HnswGraph::restore() reads.
  [[nodiscard]] std::uint32_t count() const noexcept {
    return static_cast<std::uint32_t>(header_.count);
  }
  [[nodiscard]] std::uint32_t entry_point() const noexcept { return header_.entry_point; }
  [[nodiscard]] std::size_t parent_fallbacks() const noexcept { return header_.parent_fallbacks; }
  /// False for a gap: an id whose insert failed.
  [[nodiscard]] bool linked(std::uint32_t id) const { return label(id) != no_label; }
  /// Always false in a version 1 file.
  [[nodiscard]] bool removed(std::uint32_t id) const;
  [[nodiscard]] std::size_t level(std::uint32_t id) const;
  /// no_id for the root and for gaps.
  [[nodiscard]] std::uint32_t parent(std::uint32_t id) const;
  /// Replaces `out` with id's neighbours on `layer` (at most level(id)).
  void neighbors(std::uint32_t id, std::size_t layer, std::vector<std::uint32_t>& out) const;

  /// Empty for a version 1 file. Only once.
  [[nodiscard]] filter::TagIndex take_tags() noexcept { return std::move(tags_); }
  /// The f32 rows, left in the mapping. The IndexFile can't be used afterwards.
  [[nodiscard]] MappedRows take_rows() &&;

 private:
  [[nodiscard]] std::span<const std::byte> bytes() const noexcept;
  [[nodiscard]] std::span<const std::byte> section(SectionId id) const;
  // id's block on `layer`: a u32 count, then the slots.
  [[nodiscard]] std::span<const std::byte> block(std::uint32_t id, std::size_t layer) const;
  [[noreturn]] void fail(SectionId id, const std::string& problem) const;

  void check_sums() const;
  void read_levels();
  void check_tree() const;
  void check_links() const;
  void check_rows() const;
  void check_tombstones() const;
  void read_tags();

  std::string name_;
  RowCheck row_check_;
  Mapping file_;
  Header header_;
  // Views of file_, looked up once because the accessors are called for every link.
  std::span<const std::byte> layer0_;
  std::span<const std::byte> upper_;
  std::span<const std::byte> levels_;
  std::span<const std::byte> parents_;
  std::span<const std::byte> labels_;
  std::span<const std::byte> tombstones_;   // empty in a version 1 file
  filter::TagIndex tags_;
  std::vector<std::uint64_t> upper_start_;  // id -> its first block in the upper section
};

}  // namespace vindex::persist
