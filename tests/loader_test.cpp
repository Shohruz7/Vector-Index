// Loader tests on tiny handcrafted files written into a per-test temp directory.
#include <gtest/gtest.h>
#include <unistd.h>  // getpid: ctest may run tests in parallel

#include <bit>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <string>
#include <vector>

#include "vindex/data.hpp"
#include "vindex/error.hpp"

namespace {

namespace fs = std::filesystem;
using vindex::FormatError;
using vindex::IoError;

// Builds a .fvecs/.ivecs byte image field by field (little-endian).
class Bytes {
 public:
  Bytes& u32(std::uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) {
      bytes_.push_back(static_cast<char>(static_cast<unsigned char>((v >> (8U * i)) & 0xFFU)));
    }
    return *this;
  }
  Bytes& i32(std::int32_t v) { return u32(std::bit_cast<std::uint32_t>(v)); }
  Bytes& f32(float v) { return u32(std::bit_cast<std::uint32_t>(v)); }
  Bytes& frow(std::initializer_list<float> values) {
    i32(static_cast<std::int32_t>(values.size()));
    for (const float v : values) {
      f32(v);
    }
    return *this;
  }
  Bytes& irow(std::initializer_list<std::int32_t> values) {
    i32(static_cast<std::int32_t>(values.size()));
    for (const std::int32_t v : values) {
      i32(v);
    }
    return *this;
  }
  Bytes& drop_last(std::size_t n) {
    bytes_.resize(bytes_.size() - n);
    return *this;
  }
  [[nodiscard]] const std::vector<char>& data() const { return bytes_; }

 private:
  std::vector<char> bytes_;
};

class LoaderTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    dir_ = fs::temp_directory_path() / std::format("vindex-loader-{}-{}", info->name(), ::getpid());
    fs::remove_all(dir_);
    fs::create_directories(dir_);
  }
  void TearDown() override { fs::remove_all(dir_); }

  [[nodiscard]] fs::path write(const std::string& name, const Bytes& b) const {
    const fs::path p = dir_ / name;
    std::ofstream out(p, std::ios::binary);
    out.write(b.data().data(), static_cast<std::streamsize>(b.data().size()));
    return p;
  }
  [[nodiscard]] const fs::path& dir() const { return dir_; }

 private:
  fs::path dir_;
};

// Asserts that `fn` throws exception type E whose message contains `needle`.
template <class E, class Fn>
void expect_error(Fn fn, const std::string& needle) {
  try {
    fn();
    ADD_FAILURE() << "expected an exception containing: " << needle;
  } catch (const E& e) {
    EXPECT_NE(std::string(e.what()).find(needle), std::string::npos)
        << "message: " << e.what() << "\nexpected to contain: " << needle;
  }
}

TEST_F(LoaderTest, FvecsRoundTrip) {
  const auto p = write("a.fvecs", Bytes{}.frow({1.0F, -2.5F, 3.0F}).frow({0.0F, 1e-7F, -1e30F}));
  const auto m = vindex::load_fvecs(p);
  ASSERT_EQ(m.rows(), 2U);
  ASSERT_EQ(m.dims(), 3U);
  EXPECT_EQ(m.row(0)[1], -2.5F);
  EXPECT_EQ(m.row(1)[1], 1e-7F);
  EXPECT_EQ(m.row(1)[2], -1e30F);
  EXPECT_EQ(vindex::load_fvecs(p, 3).rows(), 2U);
}

TEST_F(LoaderTest, IvecsRoundTrip) {
  const auto p = write("gt.ivecs", Bytes{}.irow({7, 0, 2147483647}).irow({1, 2, 3}));
  const auto m = vindex::load_ivecs(p);
  ASSERT_EQ(m.rows(), 2U);
  ASSERT_EQ(m.dims(), 3U);
  EXPECT_EQ(m.row(0)[0], 7U);
  EXPECT_EQ(m.row(0)[2], 2147483647U);
  EXPECT_EQ(m.row(1)[2], 3U);
}

TEST_F(LoaderTest, SpansMultipleReadChunks) {
  // 4 MiB chunks; 1100 rows of dim 1024 (4100 B) need two chunks.
  Bytes b;
  for (int r = 0; r < 1100; ++r) {
    b.i32(1024);
    for (int c = 0; c < 1024; ++c) {
      b.f32(static_cast<float>((r * 1024) + c));
    }
  }
  const auto m = vindex::load_fvecs(write("big.fvecs", b));
  ASSERT_EQ(m.rows(), 1100U);
  EXPECT_EQ(m.row(1099)[1023], static_cast<float>((1099 * 1024) + 1023));
  EXPECT_EQ(m.row(1022)[5], static_cast<float>((1022 * 1024) + 5));
}

TEST_F(LoaderTest, MissingFile) {
  expect_error<IoError>([&] { (void)vindex::load_fvecs(dir() / "nope.fvecs"); }, "nope.fvecs");
}

TEST_F(LoaderTest, DirectoryIsNotAFile) {
  expect_error<IoError>([&] { (void)vindex::load_fvecs(dir()); }, "not a regular file");
}

TEST_F(LoaderTest, EmptyFile) {
  const auto p = write("e.fvecs", Bytes{});
  expect_error<FormatError>([&] { (void)vindex::load_fvecs(p); }, "empty file");
}

TEST_F(LoaderTest, TruncatedInsideFirstHeader) {
  const auto p = write("h.fvecs", Bytes{}.i32(3).drop_last(2));
  expect_error<FormatError>([&] { (void)vindex::load_fvecs(p); }, "truncated");
}

TEST_F(LoaderTest, TruncatedMidRow) {
  const auto p = write("t.fvecs", Bytes{}.frow({1, 2, 3}).frow({4, 5, 6}).drop_last(5));
  expect_error<FormatError>([&] { (void)vindex::load_fvecs(p); },
                            "11 trailing bytes after 1 complete rows");
}

TEST_F(LoaderTest, TruncatedInsideLaterHeader) {
  const auto p = write("t2.fvecs", Bytes{}.frow({1, 2}).frow({3, 4}).i32(2).drop_last(1));
  expect_error<FormatError>([&] { (void)vindex::load_fvecs(p); }, "truncated: 3 trailing bytes");
}

TEST_F(LoaderTest, WrongDimOnLaterRow) {
  // Row 3's header says 2, but its payload is 3 values, so the size check alone can't catch it.
  Bytes b;
  b.frow({1, 2, 3}).frow({1, 2, 3}).frow({1, 2, 3});
  b.i32(2).f32(1).f32(2).f32(3);
  const auto p = write("d.fvecs", b);
  expect_error<FormatError>([&] { (void)vindex::load_fvecs(p); },
                            "row 3 at byte 48 has dim 2, expected 3");
}

TEST_F(LoaderTest, ExpectedDimsMismatch) {
  const auto p = write("x.fvecs", Bytes{}.frow({1, 2, 3}));
  expect_error<FormatError>([&] { (void)vindex::load_fvecs(p, 128); }, "dim 3, expected 128");
}

TEST_F(LoaderTest, ZeroOrNegativeOrHugeDim) {
  expect_error<FormatError>(
      [&] { (void)vindex::load_fvecs(write("z.fvecs", Bytes{}.i32(0).i32(0))); }, "invalid dim 0");
  expect_error<FormatError>(
      [&] { (void)vindex::load_fvecs(write("n.fvecs", Bytes{}.i32(-4).i32(0))); },
      "invalid dim -4");
  expect_error<FormatError>(
      [&] { (void)vindex::load_fvecs(write("h.fvecs", Bytes{}.i32(1 << 30).i32(0))); },
      "invalid dim 1073741824");
}

TEST_F(LoaderTest, IvecsNegativeValue) {
  const auto p = write("neg.ivecs", Bytes{}.irow({1, 2}).irow({3, -1}));
  expect_error<FormatError>([&] { (void)vindex::load_ivecs(p); },
                            "row 1 column 1 at byte 20 has negative value -1");
}

TEST_F(LoaderTest, IvecsSharesShapeChecks) {
  const auto p = write("t.ivecs", Bytes{}.irow({1, 2}).drop_last(1));
  expect_error<FormatError>([&] { (void)vindex::load_ivecs(p); }, "truncated");
}

TEST(Hdf5, ClearErrorWhenUnsupported) {
  if (vindex::hdf5_supported()) {
    GTEST_SKIP() << "built with HDF5";
  }
  expect_error<vindex::Error>([] { (void)vindex::load_hdf5_f32("glove.hdf5", "train"); },
                              "without HDF5 support");
}

}  // namespace
