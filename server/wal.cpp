#include "wal.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <optional>
#include <string_view>
#include <system_error>

#include "errors.hpp"
#include "vindex/error.hpp"
#include "wal_format.hpp"

namespace vindex::server {

namespace {

constexpr std::string_view segment_prefix = "wal-";
constexpr std::string_view segment_suffix = ".log";
constexpr std::string_view snapshot_prefix = "snapshot-";
constexpr std::string_view snapshot_suffix = ".vidx";

/// The LSN in `name`, if it is exactly what segment_name() or snapshot_name() makes.
std::optional<std::uint64_t> lsn_in(std::string_view name, std::string_view prefix,
                                    std::string_view suffix) {
  if (!name.starts_with(prefix) || !name.ends_with(suffix) ||
      name.size() != prefix.size() + 20 + suffix.size()) {
    return std::nullopt;
  }
  const std::string_view digits = name.substr(prefix.size(), 20);
  std::uint64_t lsn = 0;
  const auto result = std::from_chars(digits.begin(), digits.end(), lsn);
  if (result.ec != std::errc() || result.ptr != digits.end()) {
    return std::nullopt;
  }
  return lsn;
}

}  // namespace

std::string segment_name(std::uint64_t lsn) {
  return std::format("{}{:020}{}", segment_prefix, lsn, segment_suffix);
}
std::string snapshot_name(std::uint64_t lsn) {
  return std::format("{}{:020}{}", snapshot_prefix, lsn, snapshot_suffix);
}

CollectionFiles list_files(const std::filesystem::path& directory) {
  CollectionFiles files;
  try {
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
      const std::string name = entry.path().filename().string();
      if (const auto segment = lsn_in(name, segment_prefix, segment_suffix)) {
        files.segments.push_back(*segment);
      } else if (const auto snapshot = lsn_in(name, snapshot_prefix, snapshot_suffix)) {
        files.snapshots.push_back(*snapshot);
      }
    }
  } catch (const std::filesystem::filesystem_error& e) {
    throw IoError(
        std::format("{}: can't list the directory: {}", directory.string(), e.code().message()));
  }
  std::ranges::sort(files.segments);
  std::ranges::sort(files.snapshots);
  return files;
}

void write_segment(const std::filesystem::path& directory, std::uint64_t lsn,
                   std::span<const std::byte> records, const persist::FileOps& ops) {
  persist::AtomicFile file(directory / segment_name(lsn), ops);
  file.write(encode_segment_header(lsn));
  file.write(records);
  file.commit();
}

WalWriter::WalWriter(const std::filesystem::path& directory, std::uint64_t segment_lsn,
                     const persist::FileOps& ops)
    : segment_lsn_(segment_lsn), file_(directory / segment_name(segment_lsn), ops) {}

void WalWriter::append(std::span<const std::byte> records) {
  synced_ = false;
  try {
    file_.write(records);
  } catch (const std::exception& e) {
    try {
      file_.cut_back();
    } catch (const std::exception& second) {
      throw WritesStopped(std::format("{}; then {}", e.what(), second.what()));
    }
    // Without this, a write that is reported as refused could be back after a power cut.
    sync();
    throw;
  }
}

void WalWriter::sync() {
  if (synced_) {
    return;
  }
  try {
    file_.sync();
  } catch (const IoError& e) {
    throw WritesStopped(e.what());
  }
  synced_ = true;
}

}  // namespace vindex::server
