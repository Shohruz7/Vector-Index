// The read-only mapped copy of the f32 vectors (ADR 0004).
#include "persist/mapped_rows.hpp"

#include <gtest/gtest.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "vindex/error.hpp"
#include "vindex/matrix.hpp"

namespace {

namespace fs = std::filesystem;
using vindex::IoError;
using vindex::Matrix;
using vindex::persist::MappedRows;
using vindex::persist::detail::write_all;

class MappedRowsTest : public testing::Test {
 protected:
  void SetUp() override {
    const auto* test = testing::UnitTest::GetInstance()->current_test_info();
    dir_ = fs::temp_directory_path() / std::format("vindex-mapped-{}-{}", ::getpid(), test->name());
    fs::create_directories(dir_);
  }
  void TearDown() override { fs::remove_all(dir_); }
  [[nodiscard]] const fs::path& dir() const { return dir_; }
  [[nodiscard]] fs::path file() const { return dir_ / "rows.tmp"; }

 private:
  fs::path dir_;
};

Matrix<float> numbered(std::size_t rows, std::size_t dims) {
  Matrix<float> m(rows, dims);
  for (std::size_t i = 0; i < rows; ++i) {
    for (std::size_t j = 0; j < dims; ++j) {
      m.row(i)[j] = static_cast<float>((i * 1000) + j);
    }
  }
  return m;
}

TEST_F(MappedRowsTest, RowsEqualTheOriginalsAndTheFileIsGone) {
  for (const std::size_t dims : {1U, 16U, 17U, 100U}) {
    const Matrix<float> m = numbered(7, dims);
    const MappedRows mapped = MappedRows::spill(file(), m, 5);  // fewer than the capacity
    EXPECT_FALSE(fs::exists(file()));
    ASSERT_EQ(mapped.rows(), 5U);
    EXPECT_EQ(mapped.size_bytes(), 5 * m.stride() * sizeof(float));
    for (std::size_t i = 0; i < 5; ++i) {
      EXPECT_TRUE(std::ranges::equal(mapped.row(i), m.row(i))) << "dims " << dims << " row " << i;
    }
  }
}

TEST_F(MappedRowsTest, MovingKeepsTheDataAndEmptiesTheSource) {
  const Matrix<float> m = numbered(3, 4);
  MappedRows a = MappedRows::spill(file(), m, 3);
  MappedRows b = std::move(a);
  EXPECT_TRUE(std::ranges::equal(b.row(2), m.row(2)));
  // NOLINTBEGIN(bugprone-use-after-move,hicpp-invalid-access-moved,clang-analyzer-cplusplus.Move)
  EXPECT_EQ(a.rows(), 0U);  // the point of the test
  EXPECT_EQ(a.size_bytes(), 0U);
  // NOLINTEND(bugprone-use-after-move,hicpp-invalid-access-moved,clang-analyzer-cplusplus.Move)
  a = std::move(b);
  EXPECT_TRUE(std::ranges::equal(a.row(1), m.row(1)));
}

TEST_F(MappedRowsTest, BadPathsThrowIoErrorNamingThePath) {
  const Matrix<float> m = numbered(2, 4);
  for (const fs::path& path : {dir() / "missing" / "rows.tmp", dir()}) {
    try {
      (void)MappedRows::spill(path, m, 2);
      ADD_FAILURE() << "no error for " << path;
    } catch (const IoError& e) {
      EXPECT_NE(std::string(e.what()).find(path.string()), std::string::npos) << e.what();
    }
  }
}

TEST_F(MappedRowsTest, AnExistingFileIsRefusedAndLeftAlone) {
  std::ofstream(file()) << "keep me";
  EXPECT_THROW((void)MappedRows::spill(file(), numbered(2, 4), 2), IoError);
  std::ifstream in(file());
  const std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  EXPECT_EQ(content, "keep me");
}

// A real short write: the file-size limit makes write() stop partway and then fail.
TEST_F(MappedRowsTest, AFailedWriteLeavesNoFile) {
  rlimit old{};
  ASSERT_EQ(getrlimit(RLIMIT_FSIZE, &old), 0);
  auto* const old_handler = std::signal(SIGXFSZ, SIG_IGN);
  rlimit small = old;
  small.rlim_cur = 4096;
  ASSERT_EQ(setrlimit(RLIMIT_FSIZE, &small), 0);
  EXPECT_THROW((void)MappedRows::spill(file(), numbered(1000, 16), 1000), IoError);
  ASSERT_EQ(setrlimit(RLIMIT_FSIZE, &old), 0);
  (void)std::signal(SIGXFSZ, old_handler);
  EXPECT_FALSE(fs::exists(file()));
}

// ---- write_all with an injected writer ----

std::vector<std::byte> written;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
int calls = 0;                   // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

ssize_t take(const void* data, std::size_t size) {
  const std::span<const std::byte> in(static_cast<const std::byte*>(data), size);
  written.insert(written.end(), in.begin(), in.end());
  return static_cast<ssize_t>(size);
}

std::vector<std::byte> payload() {
  std::vector<std::byte> bytes(100);
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    bytes[i] = static_cast<std::byte>(i);
  }
  return bytes;
}

TEST(WriteAll, ResumesPartialWritesAndRetriesEintr) {
  written.clear();
  calls = 0;
  const auto bytes = payload();
  write_all(-1, bytes, "f", [](int, const void* data, std::size_t size) -> ssize_t {
    if (++calls == 2) {
      errno = EINTR;
      return -1;
    }
    return take(data, std::min<std::size_t>(size, 7));
  });
  EXPECT_EQ(written, bytes);
}

TEST(WriteAll, ZeroOrAnErrorAfterAPartialWriteThrows) {
  const auto bytes = payload();
  EXPECT_THROW(
      write_all(-1, bytes, "f", [](int, const void*, std::size_t) -> ssize_t { return 0; }),
      IoError);
  calls = 0;
  EXPECT_THROW(write_all(-1, bytes, "f",
                         [](int, const void*, std::size_t) -> ssize_t {
                           if (++calls == 1) {
                             return 7;
                           }
                           errno = ENOSPC;
                           return -1;
                         }),
               IoError);
}

}  // namespace
