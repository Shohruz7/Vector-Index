// add() with tags when memory runs out: its own program, because it replaces operator new.
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <string>
#include <vector>

#include "index_files.hpp"
#include "temp_dir.hpp"
#include "vindex/filter.hpp"
#include "vindex/index.hpp"

namespace {

// The allocation that fails, counted from here; 0: none does.
std::size_t countdown = 0;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

}  // namespace

// Every form that the standard library pairs with the plain operator delete, or ASan reports a
// mismatch. Not inlined, or GCC sees free() on a pointer from operator new and warns.
// NOLINTBEGIN(cppcoreguidelines-no-malloc,hicpp-no-malloc,cppcoreguidelines-owning-memory,misc-const-correctness)
[[gnu::noinline]] void* operator new(std::size_t size, const std::nothrow_t& /*tag*/) noexcept {
  if (countdown != 0) {
    --countdown;
    if (countdown == 0) {
      return nullptr;
    }
  }
  return std::malloc(size == 0 ? 1 : size);
}
[[gnu::noinline]] void* operator new(std::size_t size) {
  void* const p = operator new(size, std::nothrow);
  if (p == nullptr) {
    throw std::bad_alloc();
  }
  return p;
}
[[gnu::noinline]] void operator delete(void* p) noexcept { std::free(p); }
[[gnu::noinline]] void operator delete(void* p, std::size_t /*size*/) noexcept { std::free(p); }
[[gnu::noinline]] void operator delete(void* p, const std::nothrow_t& /*tag*/) noexcept {
  std::free(p);
}
// NOLINTEND(cppcoreguidelines-no-malloc,hicpp-no-malloc,cppcoreguidelines-owning-memory,misc-const-correctness)

namespace {

using vindex::Index;
using vindex::Tag;
using vindex::test::read_bytes;
using vindex::test::small_integers;
using vindex::test::TempDir;

// The third add shares one tag with the others and brings new ones; capacity 64 makes "shared"
// become a bitmap in it.
TEST(TaggedAdd, ChangesNothingWhicheverAllocationFails) {
  const TempDir dir;
  const auto before = dir.file("before");
  const auto after = dir.file("after");
  const auto data = small_integers(4, 6, 1);
  Index index({.dims = 6, .m = 3, .ef_construction = 20, .capacity = 64});
  for (std::size_t i = 0; i < data.rows(); ++i) {
    const std::vector<Tag> tags{
        {.key = "shared", .value = "a value too long for the small-string buffer"},
        {.key = "a key too long for the small-string buffer " + std::to_string(i), .value = i},
        {.key = "shared", .value = i}};
    index.save(before);
    std::size_t failures = 0;
    for (bool added = false; !added;) {
      countdown = failures + 1;
      try {
        index.add(data.row(i), i, tags);
        added = true;
      } catch (const std::bad_alloc&) {
        ++failures;
      }
      countdown = 0;
      if (!added) {
        index.save(after);
        ASSERT_EQ(read_bytes(after), read_bytes(before)) << "vector " << i << ", " << failures;
      }
    }
    EXPECT_GT(failures, 5U);
    EXPECT_EQ(index.size(), i + 1);
    EXPECT_EQ(index.search_filtered(data.row(i), 10, 10, {{"shared", {i}}}).size(), 1U);
  }
}

}  // namespace
