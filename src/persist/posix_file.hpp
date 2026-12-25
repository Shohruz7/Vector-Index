#pragma once

// Small wrappers over POSIX file calls, shared by the index file (ADR 0007) and the quantizer's
// scratch file (ADR 0004). Everything throws IoError naming the path.

#include <sys/types.h>

#include <cstddef>
#include <filesystem>
#include <memory>
#include <span>

namespace vindex::persist {

/// unique_ptr's deleter for a mapping of `bytes` bytes.
struct Unmap {
  std::size_t bytes = 0;
  void operator()(const std::byte* data) const noexcept;
};
/// A read-only mapping of a whole file; get_deleter().bytes is its size.
using Mapping = std::unique_ptr<const std::byte, Unmap>;

/// Maps an existing regular file. An empty file gives a null Mapping (it can't be mapped).
[[nodiscard]] Mapping map_file(const std::filesystem::path& path);

namespace detail {

[[noreturn]] void fail(const char* what, const std::filesystem::path& path, int error);

/// Maps the first `bytes` (> 0) bytes of an open file, which must be at least that long.
[[nodiscard]] Mapping map_descriptor(int fd, std::size_t bytes, const std::filesystem::path& path);

using WriteFn = ssize_t (*)(int fd, const void* data, std::size_t size);

/// Writes all of `bytes` with `write`: resumes partial writes, retries EINTR, treats a return of 0
/// as a failure, and passes at most 1 GiB per call (macOS rejects more than INT_MAX). `write` is a
/// parameter so tests can inject failures.
void write_all(int fd, std::span<const std::byte> bytes, const std::filesystem::path& path,
               WriteFn write);

}  // namespace detail

/// The system calls an AtomicFile makes; tests replace them to inject failures. Like the calls
/// they stand for, each returns -1 and sets errno on failure.
struct FileOps {
  detail::WriteFn write;
  int (*sync)(int fd);  // until the data is on the disk, not only in the drive's cache
  int (*rename)(const char* from, const char* to);
  int (*sync_dir)(const char* directory);
};
extern const FileOps posix_ops;

/// Replaces the file at `path` all at once: writes `<path>.tmp`, and commit() syncs it and renames
/// it over `path`. Until then `path` is untouched, and a kill leaves at most the .tmp, which the
/// next AtomicFile for this path overwrites. A symlink at `path` is replaced, not followed. Not for
/// two writers of the same path at once.
class AtomicFile {
 public:
  explicit AtomicFile(std::filesystem::path path, const FileOps& ops = posix_ops);
  AtomicFile(const AtomicFile&) = delete;
  AtomicFile& operator=(const AtomicFile&) = delete;
  AtomicFile(AtomicFile&&) = delete;
  AtomicFile& operator=(AtomicFile&&) = delete;
  /// Removes the .tmp unless commit() renamed it.
  ~AtomicFile();

  /// Appends.
  void write(std::span<const std::byte> bytes);
  /// Overwrites the start of the file. Only commit() may follow.
  void write_start(std::span<const std::byte> bytes);
  /// If this throws, `path` is unchanged, unless only syncing the directory failed: then the new
  /// file is in place, but a power cut could still undo that.
  void commit();

 private:
  std::filesystem::path path_;
  std::filesystem::path tmp_;
  const FileOps& ops_;
  int fd_;
  bool renamed_ = false;
};

}  // namespace vindex::persist
