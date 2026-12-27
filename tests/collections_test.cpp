// Opening, creating and finding a server's collections (ADR 0016).
#include "collections.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "api.hpp"
#include "log.hpp"
#include "temp_dir.hpp"
#include "vindex/error.hpp"
#include "vindex/index.hpp"
#include "wal.hpp"

namespace {

namespace fs = std::filesystem;
using vindex::IndexParams;
using vindex::InvalidArgument;
using vindex::IoError;
using vindex::server::Collection;
using vindex::server::CollectionOptions;
using vindex::server::Collections;
using vindex::server::CollectionsOptions;
using vindex::server::RequestError;
using vindex::server::reserved_memory;
using vindex::server::snapshot_name;
using vindex::test::Log;
using vindex::test::TempDir;

constexpr IndexParams small{.dims = 2, .m = 4, .ef_construction = 20, .capacity = 100};

/// "<status> <code>" of the RequestError that `f` throws.
std::string refusal(const std::function<void()>& f) {
  try {
    f();
  } catch (const RequestError& e) {
    return std::to_string(e.error().status) + " " + e.error().code;
  }
  return "accepted";
}

class CollectionsTest : public testing::Test {
 protected:
  [[nodiscard]] CollectionsOptions options() {
    return {.collection =
                [this](const std::string&) {
                  CollectionOptions o;
                  o.log = [this](std::string_view line) { log_.add(line); };
                  return o;
                },
            .log = [this](std::string_view line) { log_.add(line); },
            .max_memory = std::size_t{1} << 30U};
  }
  [[nodiscard]] fs::path data() const { return dir_.file(""); }
  [[nodiscard]] const Log& log() const { return log_; }

 private:
  TempDir dir_;
  Log log_;
};

TEST_F(CollectionsTest, CreatesFindsAndReopens) {
  {
    Collections all(data(), options());
    EXPECT_EQ(refusal([&] { (void)all.get("a"); }), "404 not_found");
    EXPECT_TRUE(all.create("a", small));
    EXPECT_FALSE(all.create("a", small));  // the same again: a client that got no answer
    IndexParams other = small;
    other.capacity = 101;
    EXPECT_EQ(refusal([&] { all.create("a", other); }), "409 exists");
    all.get("a")->upsert({{.id = 1, .vector = {1, 2}, .tags = {}}});
  }
  Collections all(data(), options());
  EXPECT_EQ(all.get("a")->stats().size, 1U);
  EXPECT_FALSE(all.create("a", small));
  EXPECT_EQ(all.all().size(), 1U);
}

TEST_F(CollectionsTest, ADamagedCollectionDoesNotStopTheOthers) {
  {
    Collections all(data(), options());
    all.create("bad", small);
    all.create("good", small);
  }
  std::ofstream(data() / "bad" / snapshot_name(0), std::ios::trunc) << "nonsense";
  Collections all(data(), options());
  EXPECT_NO_THROW((void)all.get("good"));
  EXPECT_EQ(refusal([&] { (void)all.get("bad"); }), "503 collection_unavailable");
  EXPECT_EQ(refusal([&] { all.create("bad", small); }), "503 collection_unavailable");
  EXPECT_EQ(all.unavailable(), 1U);
  EXPECT_EQ(all.all().size(), 1U);
  EXPECT_TRUE(log().has("collection bad can't be opened"));
}

TEST_F(CollectionsTest, IgnoresAnUnfinishedCreationAndOtherFiles) {
  {
    (void)Collection::create(data() / "a", small);
  }
  fs::remove(data() / "a" / snapshot_name(0));  // killed before the snapshot
  fs::create_directory(data() / "Not a name");
  std::ofstream(data() / "file") << "x";
  Collections all(data(), options());
  EXPECT_EQ(all.unavailable(), 0U);
  EXPECT_TRUE(log().has("unfinished creation"));
  EXPECT_TRUE(log().has("Not a name: ignored"));
  EXPECT_TRUE(all.create("a", small));
}

TEST_F(CollectionsTest, RefusesASecondServerOnTheSameDirectory) {
  const Collections all(data(), options());
  EXPECT_THROW(Collections(data(), options()), IoError);
  EXPECT_THROW(Collections(data() / "missing", options()), IoError);
}

TEST_F(CollectionsTest, LimitsMemoryBeforeAnythingIsCreated) {
  CollectionsOptions o = options();
  o.max_memory = 2 * reserved_memory(small, 1);
  {
    Collections all(data(), o);
    EXPECT_TRUE(all.create("a", small));
    IndexParams more = small;
    more.capacity = 101;
    EXPECT_THROW(all.create("b", more), InvalidArgument);
    EXPECT_FALSE(fs::exists(data() / "b"));
    EXPECT_TRUE(all.create("b", small));
    EXPECT_THROW(all.create("c", small), InvalidArgument);
    const IndexParams huge{
        .dims = 4096, .m = 1024, .ef_construction = 1, .capacity = 4'000'000'000};
    EXPECT_THROW(all.create("c", huge), InvalidArgument);
  }
  o.max_memory = 1;  // lowered later: what is there stays reachable
  Collections all(data(), o);
  EXPECT_EQ(all.all().size(), 2U);
  EXPECT_THROW(all.create("c", small), InvalidArgument);
}

TEST_F(CollectionsTest, LimitsTheirNumber) {
  CollectionsOptions o = options();
  o.max_count = 2;
  Collections all(data(), o);
  all.create("a", small);
  all.create("b", small);
  EXPECT_THROW(all.create("c", small), InvalidArgument);
  EXPECT_FALSE(all.create("b", small));
}

TEST_F(CollectionsTest, CreatingFromManyThreadsMakesItOnce) {
  Collections all(data(), options());
  std::atomic<int> created = 0;
  {
    std::vector<std::jthread> threads;
    threads.reserve(8);
    for (int i = 0; i < 8; ++i) {
      threads.emplace_back([&] {
        created += all.create("a", small) ? 1 : 0;
        (void)all.get("a")->stats();
        (void)all.all();
      });
    }
  }
  EXPECT_EQ(created, 1);
}

TEST(ReservedMemory, GrowsWithSearchesAndNeverWraps) {
  EXPECT_EQ(reserved_memory(small, 3) - reserved_memory(small, 1), std::size_t{8} * small.capacity);
  const IndexParams huge{
      .dims = std::size_t{1} << 62U, .m = 1024, .ef_construction = 1, .capacity = 4'000'000'000};
  EXPECT_EQ(reserved_memory(huge, 4096), std::numeric_limits<std::size_t>::max());
}

}  // namespace
