// Every SIMD kernel against scalar and a double-precision reference (SPEC §6.2, ADR 0002).
// Tolerances: see distance_property_test.cpp.
//
// A kernel this CPU can't run is skipped, unless it is named in VINDEX_REQUIRE_KERNELS (a
// comma-separated list, set in CI), in which case its tests fail.
#include <gtest/gtest.h>
#include <sys/mman.h>
#include <unistd.h>
// rapidcheck/gtest.h requires gtest.h first.
#include <rapidcheck/gtest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <sstream>
#include <string>
#include <vector>

#include "distance/distance.hpp"
#include "distance/kernels.hpp"
#include "test_data.hpp"
#include "vindex/data.hpp"

namespace {

namespace dist = vindex::distance;
using dist::Kernels;
using dist::Target;

constexpr double tolerance = 1e-5;

std::string target_name(Target t) {
  switch (t) {
    case Target::scalar:
      return "scalar";
    case Target::neon:
      return "neon";
    case Target::avx2:
      return "avx2";
    case Target::avx512:
      return "avx512";
  }
  return "unknown";
}

bool required(const std::string& name) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): no threads are running
  const char* env = std::getenv("VINDEX_REQUIRE_KERNELS");
  return env != nullptr &&
         ("," + std::string(env) + ",").find("," + name + ",") != std::string::npos;
}

struct Reference {
  double l2_sq = 0.0;
  double dot = 0.0;
  double abs_dot = 0.0;
};

Reference reference(std::span<const float> a, std::span<const float> b) {
  Reference r;
  for (std::size_t i = 0; i < a.size(); ++i) {
    const double x = a[i];
    const double y = b[i];
    r.l2_sq += (x - y) * (x - y);
    r.dot += x * y;
    r.abs_dot += std::abs(x * y);
  }
  return r;
}

rc::Gen<std::vector<float>> gen_vector(std::size_t n) {
  return rc::gen::container<std::vector<float>>(
      n, rc::gen::map(rc::gen::inRange(-1'000'000, 1'000'001),
                      [](int v) { return static_cast<float>(v) / 1000.0F; }));
}

struct ReferenceI8 {
  std::int64_t l2_sq = 0;
  std::int64_t dot = 0;
};

ReferenceI8 reference(std::span<const std::int8_t> a, std::span<const std::int8_t> b) {
  ReferenceI8 r;
  for (std::size_t i = 0; i < a.size(); ++i) {
    const std::int64_t d = std::int64_t{a[i]} - std::int64_t{b[i]};
    r.l2_sq += d * d;
    r.dot += std::int64_t{a[i]} * std::int64_t{b[i]};
  }
  return r;
}

rc::Gen<std::vector<std::int8_t>> gen_codes(std::size_t n) {
  return rc::gen::container<std::vector<std::int8_t>>(
      n,
      rc::gen::map(rc::gen::inRange(-127, 128), [](int v) { return static_cast<std::int8_t>(v); }));
}

class KernelTest : public testing::TestWithParam<Target> {
 protected:
  void SetUp() override {
    kernels_ = dist::kernels_for(GetParam());
    if (kernels_ == nullptr) {
      const std::string name = target_name(GetParam());
      if (required(name)) {
        // Fatal: after a non-fatal failure gtest would still run the test body.
        FAIL() << name << " is in VINDEX_REQUIRE_KERNELS but can't run here";
      }
      GTEST_SKIP() << "this CPU or build can't run " << name;
    }
  }
  [[nodiscard]] const Kernels& kernels() const { return *kernels_; }

 private:
  const Kernels* kernels_ = nullptr;
};

TEST_P(KernelTest, HasItsOwnName) { EXPECT_EQ(kernels().name, target_name(GetParam())); }

TEST_P(KernelTest, MatchesScalarAndDoubleReference) {
  const Kernels& k = kernels();
  const Kernels& scalar = dist::scalar_kernels;
  EXPECT_TRUE(rc::check([&] {
    const auto n = *rc::gen::inRange<std::size_t>(1, 1025);
    const auto a = *gen_vector(n);
    const auto b = *gen_vector(n);
    const Reference ref = reference(a, b);

    const double l2 = k.l2_sq(a.data(), b.data(), n);
    RC_ASSERT(std::abs(l2 - ref.l2_sq) <= tolerance * ref.l2_sq);
    RC_ASSERT(std::abs(l2 - static_cast<double>(scalar.l2_sq(a.data(), b.data(), n))) <=
              tolerance * ref.l2_sq);
    RC_ASSERT(static_cast<double>(k.l2_sq(b.data(), a.data(), n)) == l2);
    RC_ASSERT(k.l2_sq(a.data(), a.data(), n) == 0.0F);

    const double dot = k.dot(a.data(), b.data(), n);
    RC_ASSERT(std::abs(dot - ref.dot) <= tolerance * ref.abs_dot);
    RC_ASSERT(std::abs(dot - static_cast<double>(scalar.dot(a.data(), b.data(), n))) <=
              tolerance * ref.abs_dot);
    RC_ASSERT(static_cast<double>(k.dot(b.data(), a.data(), n)) == dot);
  }));
}

// Integer inputs make every sum exact, so any lane or tail bug is a mismatch. The vectors end
// exactly at the end of their allocation, so ASan reports any read past n.
TEST_P(KernelTest, EveryLengthAndMisalignmentIsExact) {
  for (std::size_t n = 0; n <= 130; ++n) {
    for (std::size_t offset = 0; offset < 4; ++offset) {
      std::vector<float> a(offset + n);
      std::vector<float> b(offset + n);
      for (std::size_t i = 0; i < a.size(); ++i) {
        a[i] = static_cast<float>(i + 1);
        b[i] = static_cast<float>(2 * i);
      }
      const auto sa = std::span<const float>(a).subspan(offset);
      const auto sb = std::span<const float>(b).subspan(offset);
      const Reference ref = reference(sa, sb);
      ASSERT_EQ(static_cast<double>(kernels().l2_sq(sa.data(), sb.data(), n)), ref.l2_sq)
          << "n=" << n << " offset=" << offset;
      ASSERT_EQ(static_cast<double>(kernels().dot(sa.data(), sb.data(), n)), ref.dot)
          << "n=" << n << " offset=" << offset;
    }
  }
}

// The page after the vectors is unreadable, so any read past n crashes, in every build and also
// where ASan can't see it (gcc doesn't check masked loads).
TEST_P(KernelTest, NeverReadsPastTheEnd) {
  const auto page = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
  void* memory = mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  ASSERT_NE(memory, MAP_FAILED);
  const std::span<float> readable(static_cast<float*>(memory), page / sizeof(float));
  const std::span<float> both(static_cast<float*>(memory), 2 * page / sizeof(float));
  ASSERT_EQ(mprotect(both.subspan(readable.size()).data(), page, PROT_NONE), 0);
  for (std::size_t n = 0; n <= 130; ++n) {
    const auto v = readable.last(n);
    EXPECT_EQ(kernels().l2_sq(v.data(), v.data(), n), 0.0F);
    EXPECT_EQ(kernels().dot(v.data(), v.data(), n), 0.0F);
  }
  EXPECT_EQ(munmap(memory, 2 * page), 0);
}

// SIFT values are small integers, so L2² is exact in float and every kernel must agree with
// scalar bit for bit. That the resulting graphs and ids are identical too is checked end to end by
// the kernel=scalar variant of the ablation smoke sweep (CI).
TEST_P(KernelTest, SiftsmallDistancesAreIdenticalToScalar) {
  const auto dir = vindex::test::data_dir() / "siftsmall";
  for (const char* file : {"siftsmall_base.fvecs", "siftsmall_query.fvecs"}) {
    if (const auto why = vindex::test::missing_data(dir / file)) {
      GTEST_SKIP() << *why;
    }
  }
  const auto base = vindex::load_fvecs(dir / "siftsmall_base.fvecs", 128);
  const auto queries = vindex::load_fvecs(dir / "siftsmall_query.fvecs", 128);
  std::size_t different = 0;
  for (std::size_t q = 0; q < queries.rows(); ++q) {
    const auto query = queries.row(q);
    for (std::size_t i = 0; i < base.rows(); ++i) {
      const auto row = base.row(i);
      if (kernels().l2_sq(query.data(), row.data(), row.size()) !=
          dist::scalar_kernels.l2_sq(query.data(), row.data(), row.size())) {
        ++different;
      }
    }
  }
  EXPECT_EQ(different, 0U);
}

TEST_P(KernelTest, Int8EqualsScalarAndReference) {
  const Kernels& k = kernels();
  const Kernels& scalar = dist::scalar_kernels;
  EXPECT_TRUE(rc::check([&] {
    const auto n = *rc::gen::inRange<std::size_t>(1, 1025);
    const auto a = *gen_codes(n);
    const auto b = *gen_codes(n);
    const ReferenceI8 ref = reference(a, b);
    RC_ASSERT(k.l2_sq_i8(a.data(), b.data(), n) == ref.l2_sq);
    RC_ASSERT(k.dot_i8(a.data(), b.data(), n) == ref.dot);
    RC_ASSERT(scalar.l2_sq_i8(a.data(), b.data(), n) == ref.l2_sq);
    RC_ASSERT(scalar.dot_i8(a.data(), b.data(), n) == ref.dot);
    RC_ASSERT(k.l2_sq_i8(b.data(), a.data(), n) == ref.l2_sq);
    RC_ASSERT(k.dot_i8(b.data(), a.data(), n) == ref.dot);
    RC_ASSERT(k.l2_sq_i8(a.data(), a.data(), n) == 0);
  }));
}

TEST_P(KernelTest, Int8EveryLengthAndMisalignmentIsExact) {
  for (std::size_t n = 0; n <= 130; ++n) {
    for (std::size_t offset = 0; offset < 4; ++offset) {
      std::vector<std::int8_t> a(offset + n);
      std::vector<std::int8_t> b(offset + n);
      for (std::size_t i = 0; i < a.size(); ++i) {
        a[i] = static_cast<std::int8_t>(static_cast<int>((i * 7) % 255) - 127);
        b[i] = static_cast<std::int8_t>(static_cast<int>((i * 11 + 3) % 255) - 127);
      }
      const auto sa = std::span<const std::int8_t>(a).subspan(offset);
      const auto sb = std::span<const std::int8_t>(b).subspan(offset);
      const ReferenceI8 ref = reference(sa, sb);
      ASSERT_EQ(kernels().l2_sq_i8(sa.data(), sb.data(), n), ref.l2_sq)
          << "n=" << n << " offset=" << offset;
      ASSERT_EQ(kernels().dot_i8(sa.data(), sb.data(), n), ref.dot)
          << "n=" << n << " offset=" << offset;
    }
  }
}

// The largest sums the contract allows, one step under int32 overflow.
TEST_P(KernelTest, Int8ExtremesAtMaxDimsDoNotOverflow) {
  const std::vector<std::int8_t> high(dist::max_i8_dims, 127);
  const std::vector<std::int8_t> low(dist::max_i8_dims, -127);
  EXPECT_EQ(kernels().l2_sq_i8(high.data(), low.data(), high.size()), 2'147'479'576);
  EXPECT_EQ(kernels().dot_i8(high.data(), low.data(), high.size()), -536'869'894);
}

TEST_P(KernelTest, Int8NeverReadsPastTheEnd) {
  const auto page = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
  void* memory = mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  ASSERT_NE(memory, MAP_FAILED);
  const std::span<std::int8_t> readable(static_cast<std::int8_t*>(memory), page);
  const std::span<std::int8_t> both(static_cast<std::int8_t*>(memory), 2 * page);
  ASSERT_EQ(mprotect(both.subspan(page).data(), page, PROT_NONE), 0);
  for (std::size_t n = 0; n <= 130; ++n) {
    const auto v = readable.last(n);
    EXPECT_EQ(kernels().l2_sq_i8(v.data(), v.data(), n), 0);
    EXPECT_EQ(kernels().dot_i8(v.data(), v.data(), n), 0);
  }
  EXPECT_EQ(munmap(memory, 2 * page), 0);
}

TEST(RequireKernels, EveryNameIsKnown) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): no threads are running
  const char* env = std::getenv("VINDEX_REQUIRE_KERNELS");
  std::istringstream names(env != nullptr ? env : "");
  for (std::string name; std::getline(names, name, ',');) {
    EXPECT_TRUE(name == "scalar" || name == "neon" || name == "avx2" || name == "avx512") << name;
  }
}

INSTANTIATE_TEST_SUITE_P(AllTargets, KernelTest,
                         testing::Values(Target::scalar, Target::neon, Target::avx2,
                                         Target::avx512),
                         [](const auto& test) { return target_name(test.param); });

}  // namespace
