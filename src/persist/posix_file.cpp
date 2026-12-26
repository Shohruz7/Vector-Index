#include "persist/posix_file.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <format>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "vindex/error.hpp"

namespace vindex::persist {

namespace {

/// Closes a descriptor.
class Closer {
 public:
  explicit Closer(int fd) : fd_(fd) {}
  Closer(const Closer&) = delete;
  Closer& operator=(const Closer&) = delete;
  Closer(Closer&&) = delete;
  Closer& operator=(Closer&&) = delete;
  ~Closer() { (void)::close(fd_); }

 private:
  int fd_;
};

// NOLINTBEGIN(cppcoreguidelines-pro-type-vararg,hicpp-vararg): POSIX open and fcntl
int open_file(const char* path, int flags, mode_t mode = 0) { return ::open(path, flags, mode); }

int sync_file(int fd) {
#ifdef F_FULLFSYNC
  // On macOS fsync() leaves the data in the drive's cache. Some file systems (network ones) don't
  // support F_FULLFSYNC; fsync() is the best there is for them. Any other error is a real one.
  if (::fcntl(fd, F_FULLFSYNC) == 0) {
    return 0;
  }
  if (errno != ENOTSUP && errno != EINVAL && errno != ENOTTY) {
    return -1;
  }
#endif
  return ::fsync(fd);
}
// NOLINTEND(cppcoreguidelines-pro-type-vararg,hicpp-vararg)

int sync_directory(const char* directory) {
  const int fd = open_file(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0) {
    return -1;
  }
  const int result = sync_file(fd);
  const int error = errno;
  (void)::close(fd);
  errno = error;
  return result;
}

}  // namespace

const FileOps posix_ops{.write = &::write,
                        .sync = &sync_file,
                        .rename = &std::rename,
                        .sync_dir = &sync_directory,
                        .truncate = &::ftruncate};

void detail::fail(const char* what, const std::filesystem::path& path, int error) {
  throw IoError(std::format("{}: {} failed: {}", path.string(), what,
                            std::generic_category().message(error)));
}

void detail::write_all(int fd, std::span<const std::byte> bytes, const std::filesystem::path& path,
                       WriteFn write) {
  constexpr std::size_t chunk = std::size_t{1} << 30U;
  while (!bytes.empty()) {
    const ssize_t n = write(fd, bytes.data(), std::min(bytes.size(), chunk));
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      fail("write", path, n < 0 ? errno : ENOSPC);
    }
    bytes = bytes.subspan(static_cast<std::size_t>(n));
  }
}

void Unmap::operator()(const std::byte* data) const noexcept {
  // SAFETY: data and bytes are exactly what mmap returned and was asked for (map_descriptor).
  (void)::munmap(const_cast<std::byte*>(data),  // NOLINT(cppcoreguidelines-pro-type-const-cast)
                 bytes);
}

Mapping detail::map_descriptor(int fd, std::size_t bytes, const std::filesystem::path& path) {
  assert(bytes > 0);
  // SAFETY: the caller's file holds at least `bytes` (> 0) bytes. The mapping is page-aligned,
  // read-only, and owned by the returned Mapping, which unmaps the same length. It stays valid
  // after the descriptor is closed and the file unlinked or replaced by a rename.
  const void* const mapped = ::mmap(nullptr, bytes, PROT_READ, MAP_SHARED, fd, 0);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-cstyle-cast,performance-no-int-to-ptr): MAP_FAILED
  if (mapped == MAP_FAILED) {
    fail("mmap", path, errno);
  }
  return {static_cast<const std::byte*>(mapped), Unmap{bytes}};
}

Mapping map_file(const std::filesystem::path& path) {
  // O_NONBLOCK: opening a pipe must not wait for a writer.
  const int fd = open_file(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
  if (fd < 0) {
    detail::fail("open", path, errno);
  }
  const Closer closer(fd);
  struct stat info{};
  if (::fstat(fd, &info) != 0) {
    detail::fail("stat", path, errno);
  }
  if (!S_ISREG(info.st_mode)) {
    throw IoError(std::format("{}: not a regular file", path.string()));
  }
  return info.st_size == 0
             ? Mapping()
             : detail::map_descriptor(fd, static_cast<std::size_t>(info.st_size), path);
}

namespace {

struct CloseDirectory {
  void operator()(DIR* directory) const noexcept { (void)::closedir(directory); }
};

// A new file every time. Emptying a leftover one would pull the rows from under an index that was
// opened from it.
int create_new(const char* path) {
  (void)::unlink(path);  // if this fails, so does the open
  return open_file(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
}

}  // namespace

std::vector<std::string> list_directory(const std::filesystem::path& path) {
  const std::unique_ptr<DIR, CloseDirectory> directory(::opendir(path.c_str()));
  if (directory == nullptr) {
    detail::fail("open directory", path, errno);
  }
  std::vector<std::string> names;
  while (true) {
    errno = 0;  // the only way to tell a failure from the end
    // NOLINTNEXTLINE(concurrency-mt-unsafe): safe, because no other thread uses `directory`
    const dirent* const entry = ::readdir(directory.get());
    if (entry == nullptr) {
      if (errno != 0) {
        detail::fail("read directory", path, errno);
      }
      return names;
    }
    // SAFETY: d_name is a null-terminated string, valid until the next readdir().
    std::string name = entry->d_name;
    if (name != "." && name != "..") {
      names.push_back(std::move(name));
    }
  }
}

AtomicFile::AtomicFile(std::filesystem::path path, const FileOps& ops)
    : path_(std::move(path)),
      tmp_(std::filesystem::path(path_) += ".tmp"),
      ops_(ops),
      fd_(create_new(tmp_.c_str())) {
  if (fd_ < 0) {
    detail::fail("create", tmp_, errno);  // no destructor runs: nothing of ours to remove
  }
}

AtomicFile::~AtomicFile() {
  (void)::close(fd_);
  if (!renamed_) {
    (void)::unlink(tmp_.c_str());  // best effort
  }
}

void AtomicFile::write(std::span<const std::byte> bytes) {
  detail::write_all(fd_, bytes, tmp_, ops_.write);
}

void AtomicFile::write_start(std::span<const std::byte> bytes) {
  if (::lseek(fd_, 0, SEEK_SET) != 0) {
    detail::fail("seek", tmp_, errno);
  }
  write(bytes);
}

void AtomicFile::commit() {
  // First, because after the rename nothing but the directory sync may fail.
  const std::filesystem::path parent = path_.parent_path();
  const std::filesystem::path directory = parent.empty() ? "." : parent;
  if (ops_.sync(fd_) != 0) {
    detail::fail("sync", tmp_, errno);
  }
  if (ops_.rename(tmp_.c_str(), path_.c_str()) != 0) {
    detail::fail("rename", path_, errno);
  }
  renamed_ = true;
  if (ops_.sync_dir(directory.c_str()) != 0) {
    detail::fail("directory sync", directory, errno);
  }
}

AppendFile::AppendFile(std::filesystem::path path, const FileOps& ops)
    : path_(std::move(path)),
      ops_(ops),
      fd_(open_file(path_.c_str(), O_WRONLY | O_APPEND | O_CLOEXEC | O_NONBLOCK)) {
  if (fd_ < 0) {
    detail::fail("open", path_, errno);
  }
  struct stat info{};
  if (::fstat(fd_, &info) != 0 || !S_ISREG(info.st_mode)) {
    (void)::close(fd_);  // no destructor runs
    throw IoError(std::format("{}: not a regular file", path_.string()));
  }
  size_ = static_cast<std::uint64_t>(info.st_size);
}

AppendFile::~AppendFile() { (void)::close(fd_); }

void AppendFile::write(std::span<const std::byte> bytes) {
  detail::write_all(fd_, bytes, path_, ops_.write);
  size_ += bytes.size();
}

void AppendFile::cut_back() {
  if (ops_.truncate(fd_, static_cast<off_t>(size_)) != 0) {
    detail::fail("truncate", path_, errno);
  }
}

void AppendFile::sync() {
  if (ops_.sync(fd_) != 0) {
    detail::fail("sync", path_, errno);
  }
}

FileLock::FileLock(const std::filesystem::path& path)
    : fd_(open_file(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0666)) {
  if (fd_ < 0) {
    detail::fail("open", path, errno);
  }
  if (::flock(fd_, LOCK_EX | LOCK_NB) != 0) {
    const int error = errno;
    (void)::close(fd_);  // no destructor runs
    if (error == EWOULDBLOCK) {
      throw IoError(std::format("{}: locked, so it is already in use", path.string()));
    }
    detail::fail("lock", path, error);
  }
}

FileLock::FileLock(FileLock&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}

FileLock::~FileLock() {
  if (fd_ >= 0) {
    (void)::close(fd_);
  }
}

}  // namespace vindex::persist
