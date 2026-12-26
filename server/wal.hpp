#pragma once

// The files of a collection's directory, and writing its log (ADR 0015).

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "persist/posix_file.hpp"

namespace vindex::server {

/// `wal-<lsn>.log`; `lsn` is that of the segment's first record.
[[nodiscard]] std::string segment_name(std::uint64_t lsn);
/// `snapshot-<lsn>.vidx`: the index after every record up to `lsn`.
[[nodiscard]] std::string snapshot_name(std::uint64_t lsn);
/// The LSN in a name that snapshot_name() made; nullopt for any other name.
[[nodiscard]] std::optional<std::uint64_t> snapshot_lsn(std::string_view name);

/// The LSNs in the names of a directory's snapshots and segments, ascending. Other files are
/// ignored. Throws IoError.
struct CollectionFiles {
  std::vector<std::uint64_t> snapshots;
  std::vector<std::uint64_t> segments;
};
[[nodiscard]] CollectionFiles list_files(const std::filesystem::path& directory);

/// Creates or replaces the segment that starts at `lsn`, all at once and synced. `records` are its
/// first bytes after the header. Throws IoError; see AtomicFile::commit() for what is then there.
void write_segment(const std::filesystem::path& directory, std::uint64_t lsn,
                   std::span<const std::byte> records, const persist::FileOps& ops);

/// Adds records to the last segment. For one thread.
class WalWriter {
 public:
  WalWriter(const std::filesystem::path& directory, std::uint64_t segment_lsn,
            const persist::FileOps& ops);

  /// Writes whole records. If that fails, it removes what it wrote, syncs, and throws IoError: the
  /// log is as it was. If that fails too, it throws WritesStopped, and the log must not be used.
  void append(std::span<const std::byte> records);

  /// Throws WritesStopped if it fails; the log must not be used afterwards. Does nothing if
  /// everything is synced.
  void sync();

  [[nodiscard]] bool synced() const noexcept { return synced_; }
  /// The LSN in the segment's name.
  [[nodiscard]] std::uint64_t segment_lsn() const noexcept { return segment_lsn_; }

 private:
  std::uint64_t segment_lsn_;
  persist::AppendFile file_;
  bool synced_ = true;
};

}  // namespace vindex::server
