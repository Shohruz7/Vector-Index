#include "persist/mapped_rows.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <cassert>
#include <cerrno>
#include <utility>

namespace vindex::persist {

namespace {

/// Closes the descriptor, and removes the file this call created. Unlinking while the rows are
/// mapped is what we want: the mapping keeps the data until it is unmapped.
class NewFile {
 public:
  explicit NewFile(const std::filesystem::path& path)
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg): POSIX open
      : path_(path), fd_(::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600)) {
    if (fd_ < 0) {
      detail::fail("create", path, errno);  // not our file: don't unlink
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

MappedRows::MappedRows(Mapping file, std::size_t offset, std::size_t rows, std::size_t dims)
    : file_(std::move(file)),
      offset_(offset),
      rows_(rows),
      dims_(dims),
      stride_((dims + Matrix<float>::lane - 1) / Matrix<float>::lane * Matrix<float>::lane) {
  assert(file_ && offset % vindex::detail::row_alignment == 0 &&
         offset <= file_.get_deleter().bytes &&
         rows * stride_ * sizeof(float) <= file_.get_deleter().bytes - offset);
}

MappedRows MappedRows::spill(const std::filesystem::path& path, const Matrix<float>& rows,
                             std::size_t count) {
  assert(count > 0 && count <= rows.rows());
  const std::span<const std::byte> bytes = std::as_bytes(rows.data().first(count * rows.stride()));
  const NewFile file(path);
  detail::write_all(file.fd(), bytes, path, &::write);
  if (::fsync(file.fd()) != 0) {  // a full disk can surface only now; fail while we still can
    detail::fail("fsync", path, errno);
  }
  return {detail::map_descriptor(file.fd(), bytes.size(), path), 0, count, rows.dims()};
}

std::span<const float> MappedRows::data() const noexcept {
  if (!file_) {
    return {};
  }
  // SAFETY: the constructor checked that rows_ * stride_ floats starting at offset_ lie inside the
  // mapping, whose start is page-aligned, so a multiple of 64 bytes is aligned for float. The
  // bytes were written as little-endian IEEE floats. Valid while *this owns file_.
  return {reinterpret_cast<const float*>(file_.get() + offset_), rows_ * stride_};
}

std::span<const float> MappedRows::row(std::size_t i) const noexcept {
  assert(i < rows());
  return data().subspan(i * stride_, dims_);
}

}  // namespace vindex::persist
