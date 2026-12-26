// A collection whose writing thread runs out of memory (ADR 0015): its own program, because it
// replaces operator new. Whatever fails, and however often, the collection must open again and
// hold every acknowledged write.
#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <map>
#include <new>
#include <string>
#include <string_view>
#include <vector>

#include "collection.hpp"
#include "errors.hpp"
#include "persist/posix_file.hpp"
#include "temp_dir.hpp"
#include "vindex/index.hpp"
#include "wal_format.hpp"

namespace {

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables)
thread_local bool victim = false;   // allocations of this thread can fail
std::atomic<bool> start = false;    // the next sync makes its thread the victim
std::atomic<std::size_t> skip = 0;  // allocations that succeed first
std::atomic<std::size_t> fail = 0;  // allocations that fail after those
std::atomic<std::size_t> failed = 0;
std::size_t refusals = 0;  // calls that threw what they may throw
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

bool must_fail() {
  if (!victim || fail == 0) {
    return false;
  }
  if (skip != 0) {
    --skip;
    return false;
  }
  --fail;
  ++failed;
  return true;
}

}  // namespace

// See tag_alloc_failure_test.cpp.
// NOLINTBEGIN(cppcoreguidelines-no-malloc,hicpp-no-malloc,cppcoreguidelines-owning-memory,misc-const-correctness)
[[gnu::noinline]] void* operator new(std::size_t size, const std::nothrow_t& /*tag*/) noexcept {
  return must_fail() ? nullptr : std::malloc(size == 0 ? 1 : size);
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

using vindex::persist::FileOps;
using vindex::persist::posix_ops;
using vindex::server::Collection;
using vindex::server::CollectionOptions;
using vindex::server::WritesStopped;
using vindex::test::TempDir;

const FileOps& failing_after_a_sync() {
  static const FileOps ops = [] {
    FileOps o = posix_ops;
    o.sync = [](int fd) {
      const int result = posix_ops.sync(fd);
      if (start.exchange(false)) {
        victim = true;
      }
      return result;
    };
    return o;
  }();
  return ops;
}

/// Lets `n` allocations of the writing thread succeed after its next sync, then fails `times`.
void arm(std::size_t n, std::size_t times) {
  failed = 0;
  skip = n;
  fail = times;
  start = true;
}
void disarm() {
  start = false;
  fail = 0;
}

CollectionOptions options() {
  CollectionOptions o;
  o.snapshot_points = std::numeric_limits<std::size_t>::max();
  o.compact_ratio = 2;
  o.log = [](std::string_view) {};
  return o;
}

using Contents = std::map<std::uint64_t, float>;
Contents contents(const Collection& c) {
  Contents out;
  for (const auto& n : c.search(std::vector{0.0F, 0.0F}, 100, 100)) {
    out.emplace(n.label, n.distance);
  }
  return out;
}

/// Runs `action` with failing memory, for every place it can start to fail, and writes afterwards.
template <class Action>
void test_every_allocation(const Action& action) {
  for (const std::size_t times : {std::size_t{1}, std::size_t{2}, std::size_t{5}}) {
    bool more = true;
    for (std::size_t n = 0; more; ++n) {
      const TempDir dir;
      Contents acknowledged;
      Contents possible;
      const auto write = [&](Collection& c, std::uint64_t id) {
        possible[id] = static_cast<float>(id * id);
        try {
          c.upsert(
              {{.id = id,
                .vector = {static_cast<float>(id), 0.0F},
                .tags = {{.key = "a key too long for the small-string buffer", .value = id}}}});
          acknowledged[id] = possible[id];
        } catch (const WritesStopped&) {
          ++refusals;
        } catch (const std::bad_alloc&) {
          ++refusals;
        }
      };
      {
        Collection c = Collection::create(
            dir.file("c"), {.dims = 2, .m = 4, .ef_construction = 20, .capacity = 50}, options(),
            failing_after_a_sync());
        write(c, 1);
        arm(n, times);
        action(c, write);
        disarm();
        more = failed != 0;
        write(c, 3);
        write(c, 4);
      }
      Contents found;
      try {
        found = contents(Collection::open(dir.file("c"), options()));
      } catch (const std::exception& e) {
        FAIL() << times << " failures after " << n << " allocations: " << e.what();
      }
      for (const auto& [id, distance] : acknowledged) {
        ASSERT_TRUE(found.contains(id)) << "lost " << id << ": " << times << " after " << n;
      }
      for (const auto& [id, distance] : found) {
        ASSERT_TRUE(possible.contains(id) && possible[id] == distance) << id;
      }
      ASSERT_LT(n, 5000U);
    }
  }
}

TEST(CollectionMemory, FailuresWhileApplyingALoggedWrite) {
  refusals = 0;
  test_every_allocation([](Collection& c, const auto& write) { write(c, 2); });
  EXPECT_GT(refusals, 0U);
}

TEST(CollectionMemory, FailuresDuringASnapshot) {
  test_every_allocation([](Collection& c, const auto& /*write*/) {
    try {
      c.snapshot();
    } catch (const WritesStopped&) {
      ++refusals;
    } catch (const std::bad_alloc&) {
      ++refusals;
    }
  });
}

TEST(CollectionMemory, AFailedCompactionKeepsTheOldIndex) {
  const TempDir dir;
  CollectionOptions o = options();
  o.compact_ratio = 0.5;
  bool compaction_failed = false;
  o.log = [&](std::string_view line) {  // on the writing thread
    if (line.ends_with("compaction: started")) {
      victim = true;
      fail = 1;
    }
    compaction_failed =
        compaction_failed || line.find("compaction failed") != std::string_view::npos;
  };
  Collection c = Collection::create(dir.file("c"), {.dims = 2, .m = 4, .capacity = 50}, o);
  c.upsert({{.id = 1, .vector = {1, 0}, .tags = {}}, {.id = 2, .vector = {2, 0}, .tags = {}}});
  c.remove({1});
  for (bool done = false; !done;) {  // refused until the attempt has failed
    try {
      c.upsert({{.id = 3, .vector = {3, 0}, .tags = {}}});
      done = true;
    } catch (const vindex::server::Unavailable&) {
      continue;
    }
  }
  c.snapshot();
  EXPECT_TRUE(compaction_failed);
  EXPECT_EQ(contents(c), (Contents{{2, 4.0F}, {3, 9.0F}}));
  EXPECT_EQ(c.stats().removed, 1U);  // and it doesn't try again at once
  EXPECT_EQ(c.stats().stopped, "");
}

}  // namespace
