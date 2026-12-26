#pragma once

// Small wrappers over POSIX file calls, shared by the index file (ADR 0007), the quantizer's
// scratch file (ADR 0004) and the server's log (ADR 0015). Everything throws IoError naming the
// path.

#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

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

/// The names in a directory, in no particular order, without "." and "..". Not
/// std::filesystem::directory_iterator, because GCC's ends the process when it runs out of memory.
[[nodiscard]] std::vector<std::string> list_directory(const std::filesystem::path& path);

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

/// The system calls an AtomicFile or AppendFile makes; tests replace them to inject failures. Like
/// the calls they stand for, each returns -1 and sets errno on failure.
struct FileOps {
  detail::WriteFn write;
  int (*sync)(int fd);  // until the data is on the disk, not only in the drive's cache
  int (*rename)(const char* from, const char* to);
  int (*sync_dir)(const char* directory);
  int (*truncate)(int fd, off_t size);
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

/// An existing regular file, opened to add bytes at its end.
class AppendFile {
 public:
  explicit AppendFile(std::filesystem::path path, const FileOps& ops = posix_ops);
  AppendFile(const AppendFile&) = delete;
  AppendFile& operator=(const AppendFile&) = delete;
  AppendFile(AppendFile&&) = delete;
  AppendFile& operator=(AppendFile&&) = delete;
  ~AppendFile();

  /// If this throws, part of `bytes` may be in the file: call cut_back() before the next write().
  void write(std::span<const std::byte> bytes);
  /// Removes what a failed write() left behind.
  void cut_back();
  /// Until the data is on the disk. Don't retry after a failure: the system may have dropped the
  /// data, and then reports success.
  void sync();

  /// Without the bytes of a failed write().
  [[nodiscard]] std::uint64_t size() const noexcept { return size_; }

 private:
  std::filesystem::path path_;
  const FileOps& ops_;
  int fd_;
  std::uint64_t size_ = 0;
};

/// Holds an exclusive lock on the file at `path`, which is created if needed. The system releases
/// it when the process ends, however it ends.
class FileLock {
 public:
  /// Throws IoError at once if someone else holds it, in this process or another.
  explicit FileLock(const std::filesystem::path& path);
  FileLock(FileLock&& other) noexcept;
  FileLock& operator=(FileLock&&) = delete;
  FileLock(const FileLock&) = delete;
  FileLock& operator=(const FileLock&) = delete;
  ~FileLock();

 private:
  int fd_;
};

}  // namespace vindex::persist
