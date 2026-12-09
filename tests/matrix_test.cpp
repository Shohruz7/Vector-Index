#include "vindex/matrix.hpp"

#include <gtest/gtest.h>

#include <bit>
#include <cstdint>
#include <utility>

namespace {

using vindex::InvalidArgument;
using vindex::Matrix;

bool is_aligned_64(const void* ptr) { return std::bit_cast<std::uintptr_t>(ptr) % 64 == 0; }

TEST(Matrix, DefaultIsEmpty) {
  const Matrix<float> m;
  EXPECT_EQ(m.rows(), 0U);
  EXPECT_EQ(m.dims(), 0U);
  EXPECT_TRUE(m.empty());
  EXPECT_TRUE(m.data().empty());
}

TEST(Matrix, StrideRoundsUpToCacheLine) {
  EXPECT_EQ(Matrix<float>(3, 1).stride(), 16U);
  EXPECT_EQ(Matrix<float>(3, 16).stride(), 16U);
  EXPECT_EQ(Matrix<float>(3, 17).stride(), 32U);
  EXPECT_EQ(Matrix<float>(3, 100).stride(), 112U);  // GloVe-100: 400 B -> 448 B
  EXPECT_EQ(Matrix<float>(3, 128).stride(), 128U);  // SIFT: exactly 512 B
  EXPECT_EQ(Matrix<std::int8_t>(3, 65).stride(), 128U);
}

TEST(Matrix, EveryRowIs64ByteAligned) {
  const Matrix<float> m(7, 13);
  for (std::size_t i = 0; i < m.rows(); ++i) {
    EXPECT_TRUE(is_aligned_64(m.row(i).data())) << "row " << i;
    EXPECT_EQ(m.row(i).size(), 13U);
  }
}

TEST(Matrix, ZeroInitialisedIncludingPadding) {
  const Matrix<float> m(5, 3);
  ASSERT_EQ(m.data().size(), 5U * 16U);
  for (const float v : m.data()) {
    EXPECT_EQ(v, 0.0F);
  }
}

TEST(Matrix, RowWritesDoNotTouchPaddingOrNeighbours) {
  Matrix<float> m(3, 5);
  for (float& v : m.row(1)) {
    v = 7.0F;
  }
  for (std::size_t j = 0; j < m.data().size(); ++j) {
    const bool in_row1 = j >= m.stride() && j < m.stride() + 5;
    EXPECT_EQ(m.data()[j], in_row1 ? 7.0F : 0.0F) << "element " << j;
  }
}

TEST(Matrix, ZeroRowsIsAllowed) {
  const Matrix<float> m(0, 8);
  EXPECT_TRUE(m.empty());
  EXPECT_EQ(m.dims(), 8U);
  EXPECT_THROW((void)m.row(0), InvalidArgument);
}

TEST(Matrix, RejectsZeroDims) { EXPECT_THROW(Matrix<float>(4, 0), InvalidArgument); }

TEST(Matrix, RejectsOverflowingSize) {
  EXPECT_THROW(Matrix<float>(std::size_t{1} << 62, 16), InvalidArgument);
  EXPECT_THROW(Matrix<float>(1, ~std::size_t{0}), InvalidArgument);
}

TEST(Matrix, RowOutOfRangeThrows) {
  Matrix<float> m(2, 4);
  EXPECT_THROW((void)m.row(2), InvalidArgument);
  const Matrix<float>& cm = m;
  EXPECT_THROW((void)cm.row(99), InvalidArgument);
}

TEST(Matrix, MoveTransfersOwnershipAndEmptiesSource) {
  Matrix<float> a(2, 3);
  a.row(1)[2] = 4.5F;
  const float* const buf = a.data().data();

  Matrix<float> b(std::move(a));
  EXPECT_EQ(b.rows(), 2U);
  EXPECT_EQ(b.row(1)[2], 4.5F);
  EXPECT_EQ(b.data().data(), buf);
  // Matrix specifies its moved-from state (empty), so inspecting it is intended.
  EXPECT_EQ(a.rows(), 0U);        // NOLINT(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
  EXPECT_TRUE(a.data().empty());  // NOLINT(bugprone-use-after-move,clang-analyzer-cplusplus.Move)

  Matrix<float> c(1, 1);
  c = std::move(b);
  EXPECT_EQ(c.rows(), 2U);
  EXPECT_EQ(c.row(1)[2], 4.5F);
}

TEST(Matrix, CloneIsDeepCopy) {
  Matrix<std::uint32_t> a(3, 2);
  a.row(2)[1] = 9;
  Matrix<std::uint32_t> b = a.clone();
  EXPECT_EQ(b.rows(), 3U);
  EXPECT_EQ(b.row(2)[1], 9U);
  b.row(2)[1] = 1;
  EXPECT_EQ(a.row(2)[1], 9U);
  EXPECT_NE(a.data().data(), b.data().data());
  EXPECT_TRUE(Matrix<float>().clone().empty());
}

}  // namespace
