#include "persist/mapped_rows.hpp"

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <format>
#include <string>
#include <system_error>

#include "vindex/error.hpp"

namespace vindex::persist {

namespace {

[[noreturn]] void fail(const char* what, const std::filesystem::path& path, int error) {
  throw IoError(std::format("{}: {} failed: {}", path.string(), what,
                            std::generic_category().message(error)));
}

/// Closes the descriptor, and removes the file this call created. Unlinking while the rows are
/// mapped is what we want: the mapping keeps the data until it is unmapped.
class NewFile {
 public:
  explicit NewFile(const std::filesystem::path& path)
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg): POSIX open
      : path_(path), fd_(::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600)) {
    if (fd_ < 0) {
      fail("create", path, errno);  // not our file: don't unlink
    }
  }
  NewFile(const NewFile&) = delete;
  NewFile& operator=(const NewFile&) = delete;
  NewFile(NewFile&&) = delete;
  NewFile& operator=(NewFile&&) = delete;
  ~NewFile() {
    (void)::unlink(path_.c_str());  // best effort
    (void)::close(fd_);
  }
  [[nodiscard]] int fd() const noexcept { return fd_; }

 private:
  const std::filesystem::path& path_;
  int fd_;
};

}  // namespace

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

MappedRows MappedRows::spill(const std::filesystem::path& path, const Matrix<float>& rows,
                             std::size_t count) {
  assert(count > 0 && count <= rows.rows());
  const std::span<const std::byte> bytes = std::as_bytes(rows.data().first(count * rows.stride()));
  const NewFile file(path);
  detail::write_all(file.fd(), bytes, path, &::write);
  if (::fsync(file.fd()) != 0) {  // a full disk can surface only now; fail while we still can
    fail("fsync", path, errno);
  }
  // SAFETY: the file holds exactly bytes.size() (> 0) bytes, written and synced above. The mapping
  // is page-aligned (so aligned for float), read-only, and owned by data_, which unmaps the same
  // length. It stays valid after the descriptor is closed and the file unlinked.
  const void* const mapped = ::mmap(nullptr, bytes.size(), PROT_READ, MAP_SHARED, file.fd(), 0);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-cstyle-cast,performance-no-int-to-ptr): MAP_FAILED
  if (mapped == MAP_FAILED) {
    fail("mmap", path, errno);
  }
  MappedRows out;
  out.data_ = {static_cast<const float*>(mapped), Unmap{bytes.size()}};
  out.rows_ = count;
  out.dims_ = rows.dims();
  out.stride_ = rows.stride();
  return out;
}

void Unmap::operator()(const float* data) const noexcept {
  // SAFETY: data and bytes are exactly what mmap returned and was asked for (see spill).
  (void)::munmap(const_cast<float*>(data), bytes);  // NOLINT(cppcoreguidelines-pro-type-const-cast)
}

std::span<const float> MappedRows::row(std::size_t i) const noexcept {
  assert(i < rows());
  // SAFETY: the mapping holds rows() * stride_ floats and i < rows(), so [i * stride_,
  // i * stride_ + dims_) lies inside it (dims_ <= stride_). Valid while *this owns data_.
  return {data_.get() + (i * stride_), dims_};
}

}  // namespace vindex::persist
