// A collection's writes, durability modes, snapshots, recovery and compaction (ADR 0015).
#include "collection.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "errors.hpp"
#include "index_files.hpp"
#include "log.hpp"
#include "persist/posix_file.hpp"
#include "temp_dir.hpp"
#include "vindex/error.hpp"
#include "vindex/filter.hpp"
#include "vindex/index.hpp"
#include "wal.hpp"
#include "wal_format.hpp"

namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using vindex::FormatError;
using vindex::IndexParams;
using vindex::InvalidArgument;
using vindex::IoError;
using vindex::persist::FileOps;
using vindex::persist::posix_ops;
using vindex::server::Collection;
using vindex::server::CollectionFull;
using vindex::server::CollectionOptions;
using vindex::server::Durability;
using vindex::server::list_files;
using vindex::server::Point;
using vindex::server::segment_name;
using vindex::server::snapshot_name;
using vindex::server::Unavailable;
using vindex::server::Upsert;
using vindex::server::WritesStopped;
using vindex::test::Log;
using vindex::test::read_bytes;
using vindex::test::TempDir;
using vindex::test::write_bytes;

constexpr IndexParams small{.dims = 2, .m = 4, .ef_construction = 20, .capacity = 100};

/// Never compacts or takes snapshots by itself.
CollectionOptions quiet(Log* log = nullptr) {
  CollectionOptions o;
  o.snapshot_points = std::numeric_limits<std::size_t>::max();
  o.compact_ratio = 2;
  o.log = [log](std::string_view line) {
    if (log != nullptr) {
      log->add(line);
    }
  };
  return o;
}

Point point(std::uint64_t id, float x) { return {.id = id, .vector = {x, 0.0F}, .tags = {}}; }

/// Every point as "id:x", by id.
std::string contents(const Collection& c) {
  auto found = c.search(std::vector{0.0F, 0.0F}, 1000, 1000);
  std::ranges::sort(found, {}, &vindex::Neighbor::label);
  std::string out;
  for (const auto& n : found) {
    out += std::to_string(n.label) + ":" + std::to_string(static_cast<int>(n.distance)) + " ";
  }
  return out;
}

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): FileOps takes no context
std::atomic<int> syncs = 0;
std::atomic<bool> sync_fails = false;
std::atomic<bool> disk_full = false;
std::atomic<bool> sync_blocks = false;
std::mutex gate;
std::condition_variable gate_changed;
int syncs_waiting = 0;
int syncs_allowed = 0;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

/// The real calls, unless one of the switches above is on.
const FileOps& switched() {
  static const FileOps ops{.write = [](int fd, const void* data, std::size_t size) -> ssize_t {
                             if (disk_full) {
                               errno = ENOSPC;
                               return size > 1 ? posix_ops.write(fd, data, size / 2), -1 : -1;
                             }
                             return posix_ops.write(fd, data, size);
                           },
                           .sync =
                               [](int fd) {
                                 if (sync_blocks) {
                                   std::unique_lock lock(gate);
                                   ++syncs_waiting;
                                   gate_changed.notify_all();
                                   gate_changed.wait(lock, [] { return syncs_allowed > 0; });
                                   --syncs_allowed;
                                   --syncs_waiting;
                                 }
                                 if (sync_fails) {
                                   errno = EIO;
                                   return -1;
                                 }
                                 ++syncs;
                                 return posix_ops.sync(fd);
                               },
                           .rename = posix_ops.rename,
                           .sync_dir = posix_ops.sync_dir,
                           .truncate = posix_ops.truncate};
  return ops;
}

class CollectionTest : public testing::Test {
 public:
  CollectionTest() {
    syncs = 0;
    sync_fails = disk_full = sync_blocks = false;
    syncs_waiting = syncs_allowed = 0;
  }

 protected:
  static void wait_for_sync() {
    std::unique_lock lock(gate);
    ASSERT_TRUE(gate_changed.wait_for(lock, 30s, [] { return syncs_waiting > 0; }));
  }
  static void allow_syncs(int n) {
    {
      const std::scoped_lock lock(gate);
      syncs_allowed = n;
    }
    gate_changed.notify_all();
  }
  [[nodiscard]] fs::path path() const { return dir_.file("c"); }
  [[nodiscard]] std::string reopened() const { return contents(Collection::open(path(), quiet())); }

 private:
  TempDir dir_;
};

class BothModes : public CollectionTest, public testing::WithParamInterface<Durability> {
 protected:
  static CollectionOptions options() {
    CollectionOptions o = quiet();
    o.mode = GetParam();
    return o;
  }
};
INSTANTIATE_TEST_SUITE_P(Modes, BothModes, testing::Values(Durability::durable, Durability::fast),
                         [](const auto& p) {
                           return p.param == Durability::durable ? "durable" : "fast";
                         });

TEST_P(BothModes, WritesAreThereAfterReopening) {
  {
    Collection c = Collection::create(path(), small, options());
    EXPECT_EQ(contents(c), "");
    c.upsert({point(1, 1), point(2, 2), point(1, 3)});  // the last one wins
    c.upsert({point(2, 4), {.id = 7, .vector = {0, 5}, .tags = {{.key = "a", .value = "b"}}}});
    c.remove({1, 99});
    EXPECT_EQ(contents(c), "2:16 7:25 ");
    EXPECT_EQ(c.stats().last_lsn, 3U);
  }
  Collection c = Collection::open(path(), options());
  EXPECT_EQ(contents(c), "2:16 7:25 ");
  EXPECT_EQ(c.search(std::vector{0.0F, 0.0F}, 5, 5, {{.key = "a", .any_of = {"b"}}}).size(), 1U);
  c.upsert({point(3, 1)});
  EXPECT_EQ(c.stats().last_lsn, 4U);
}

TEST_F(CollectionTest, BadRequestsChangeNothing) {
  Collection c = Collection::create(path(), small, quiet());
  constexpr float nan = std::numeric_limits<float>::quiet_NaN();
  EXPECT_THROW(c.upsert({point(1, 1), point(2, nan)}), InvalidArgument);
  EXPECT_THROW(c.upsert({{.id = 1, .vector = {1.0F}, .tags = {}}}), InvalidArgument);
  EXPECT_THROW(c.upsert({point(vindex::no_label, 1)}), InvalidArgument);
  EXPECT_THROW(c.remove({vindex::no_label}), InvalidArgument);
  c.upsert({});
  c.remove({});
  EXPECT_EQ(c.stats().last_lsn, 0U);
  EXPECT_EQ(contents(c), "");
}

TEST_F(CollectionTest, CreateAndOpenCheckTheDirectory) {
  EXPECT_THROW((void)Collection::open(path(), quiet()), IoError);
  EXPECT_THROW((void)Collection::create(path(), {.dims = 0, .capacity = 1}, quiet()),
               InvalidArgument);
  EXPECT_FALSE(fs::exists(path()));
  EXPECT_THROW((void)Collection::create(path() / "deeper", small, quiet()), IoError);
  {
    const Collection c = Collection::create(path(), small, quiet());
    EXPECT_THROW((void)Collection::open(path(), quiet()), IoError);  // in use
    EXPECT_THROW((void)Collection::create(path(), small, quiet()), IoError);
  }
  EXPECT_THROW((void)Collection::create(path(), small, quiet()), InvalidArgument);
  // Killed before the snapshot: not a collection yet, and can be created again.
  fs::remove(path() / snapshot_name(0));
  EXPECT_THROW((void)Collection::open(path(), quiet()), FormatError);
  EXPECT_EQ(contents(Collection::create(path(), small, quiet())), "");
}

// ---- durability ----

TEST_F(CollectionTest, DurableAcknowledgesOnlyAfterTheSync) {
  Collection c = Collection::create(path(), small, quiet(), switched());
  sync_blocks = true;
  auto first = std::async(std::launch::async, [&] { c.upsert({point(1, 1)}); });
  wait_for_sync();
  // These arrive during the sync and must share the next one.
  std::vector<std::future<void>> others;
  for (std::uint64_t id = 2; id <= 5; ++id) {
    others.push_back(std::async(std::launch::async, [&c, id] { c.upsert({point(id, 1)}); }));
  }
  EXPECT_EQ(first.wait_for(200ms), std::future_status::timeout);
  EXPECT_EQ(contents(c), "");  // nor can a search see it
  allow_syncs(1);
  first.get();
  EXPECT_EQ(contents(c), "1:1 ");
  wait_for_sync();
  for (auto& other : others) {
    EXPECT_EQ(other.wait_for(20ms), std::future_status::timeout);
  }
  EXPECT_EQ(contents(c), "1:1 ");
  sync_blocks = false;  // on a busy machine, some of them may only arrive now
  allow_syncs(1);
  for (auto& other : others) {
    other.get();
  }
  EXPECT_LT(c.stats().syncs, 5U);
  EXPECT_EQ(contents(c), "1:1 2:1 3:1 4:1 5:1 ");
}

TEST_F(CollectionTest, FastAcknowledgesDuringTheSyncAndSyncsSoonAfter) {
  CollectionOptions o = quiet();
  o.mode = Durability::fast;
  o.sync_interval = 50ms;
  Collection c = Collection::create(path(), small, o, switched());
  syncs = 0;
  c.upsert({point(1, 1)});
  const auto deadline = std::chrono::steady_clock::now() + 30s;
  while (syncs == 0 && std::chrono::steady_clock::now() < deadline) {  // no further write needed
    std::this_thread::sleep_for(1ms);
  }
  EXPECT_EQ(syncs, 1);
  std::this_thread::sleep_for(200ms);
  EXPECT_EQ(syncs, 1);  // nothing new to sync
}

TEST_F(CollectionTest, FastDoesNotWaitForASync) {
  CollectionOptions o = quiet();
  o.mode = Durability::fast;
  o.sync_interval = 1h;
  Collection c = Collection::create(path(), small, o, switched());
  syncs = 0;
  for (std::uint64_t id = 0; id < 20; ++id) {
    c.upsert({point(id, 1)});
  }
  EXPECT_EQ(syncs, 0);
}

TEST_F(CollectionTest, GroupWaitCollectsRequests) {
  CollectionOptions o = quiet();
  o.group_wait = 300ms;
  Collection c = Collection::create(path(), small, o);
  std::vector<std::future<void>> writes;
  writes.reserve(8);
  for (std::uint64_t id = 0; id < 8; ++id) {
    writes.push_back(std::async(std::launch::async, [&c, id] { c.upsert({point(id, 1)}); }));
  }
  for (auto& w : writes) {
    w.get();
  }
  EXPECT_LT(c.stats().syncs, 8U);
}

TEST_F(CollectionTest, AFailedSyncStopsWritesUntilReopened) {
  for (const Durability mode : {Durability::durable, Durability::fast}) {
    CollectionOptions o = quiet();
    o.mode = mode;
    const fs::path where = path() += mode == Durability::fast ? "-fast" : "";
    int before = 0;
    {
      Collection c = Collection::create(where, small, o, switched());
      c.upsert({point(1, 1)});
      sync_fails = true;
      EXPECT_THROW(
          {
            c.upsert({point(2, 1)});
            c.snapshot();  // in fast mode, the first call that has to sync
          },
          WritesStopped);
      sync_fails = false;  // a retry would succeed, and must not happen
      before = syncs;
      EXPECT_THROW(c.upsert({point(3, 1)}), WritesStopped);
      EXPECT_THROW(c.remove({1}), WritesStopped);
      EXPECT_THROW(c.snapshot(), WritesStopped);
      EXPECT_NE(c.stats().stopped.find("sync"), std::string::npos);
      EXPECT_TRUE(contents(c).starts_with("1:1 "));  // searches go on
    }
    EXPECT_EQ(syncs, before);  // not even while closing
    Collection c = Collection::open(where, o);
    EXPECT_EQ(contents(c), "1:1 2:1 ");  // it was logged; "may or may not be there"
    c.upsert({point(3, 1)});
    EXPECT_EQ(contents(c), "1:1 2:1 3:1 ");
  }
}

TEST_F(CollectionTest, AFullDiskRejectsWritesUntilThereIsSpace) {
  {
    Collection c = Collection::create(path(), small, quiet(), switched());
    c.upsert({point(1, 1)});
    disk_full = true;
    EXPECT_THROW(c.upsert({point(2, 1)}), IoError);
    EXPECT_THROW(c.remove({1}), IoError);
    EXPECT_EQ(contents(c), "1:1 ");
    disk_full = false;
    c.upsert({point(3, 1)});
    EXPECT_EQ(c.stats().last_lsn, 2U);
  }
  EXPECT_EQ(reopened(), "1:1 3:1 ");
}

TEST_F(CollectionTest, AFullDiskWhileOpeningLeavesSearches) {
  {
    Collection c = Collection::create(path(), small, quiet());
    c.upsert({point(1, 1)});
  }
  disk_full = true;
  {
    Collection c = Collection::open(path(), quiet(), switched());
    EXPECT_EQ(contents(c), "1:1 ");
    disk_full = false;
    EXPECT_THROW(c.upsert({point(2, 1)}), WritesStopped);
  }
  EXPECT_EQ(reopened(), "1:1 ");
}

TEST_F(CollectionTest, ClosingSyncsTheLog) {
  CollectionOptions o = quiet();
  o.mode = Durability::fast;
  o.sync_interval = 1h;
  int before = 0;
  {
    Collection c = Collection::create(path(), small, o, switched());
    c.upsert({point(1, 1)});  // may be synced at once
    c.upsert({point(2, 1)});
    before = syncs;
  }
  EXPECT_EQ(syncs, before + 1);
  EXPECT_EQ(reopened(), "1:1 2:1 ");
}

TEST_F(CollectionTest, AFailedDirectorySyncOfANewSegmentStopsWrites) {
  static std::atomic<bool> fails;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
  fails = false;
  FileOps ops = posix_ops;
  ops.sync_dir = [](const char* directory) {
    if (fails) {
      errno = EIO;
      return -1;
    }
    return posix_ops.sync_dir(directory);
  };
  {
    Collection c = Collection::create(path(), small, quiet(), ops);
    c.upsert({point(1, 1)});
    fails = true;
    EXPECT_THROW(c.snapshot(), WritesStopped);
    fails = false;
    EXPECT_THROW(c.upsert({point(2, 1)}), WritesStopped);
    EXPECT_EQ(contents(c), "1:1 ");
  }
  EXPECT_EQ(reopened(), "1:1 ");
}

// ---- snapshots and recovery ----

using Lsns = std::vector<std::uint64_t>;

TEST_F(CollectionTest, SnapshotsKeepTwoAndTheLogOfTheOlder) {
  {
    Collection c = Collection::create(path(), small, quiet());
    c.snapshot();  // nothing new
    EXPECT_EQ(list_files(path()).snapshots, Lsns{0});
    for (std::uint64_t id = 1; id <= 4; ++id) {
      c.upsert({point(id, 1)});
      c.snapshot();
      EXPECT_EQ(c.stats().snapshot_lsn, id);
      EXPECT_EQ(list_files(path()).snapshots, (Lsns{id - 1, id}));
      EXPECT_EQ(list_files(path()).segments, (Lsns{id, id + 1}));
    }
    c.upsert({point(5, 1)});
  }
  EXPECT_EQ(reopened(), "1:1 2:1 3:1 4:1 5:1 ");
}

TEST_F(CollectionTest, SnapshotsHappenByThemselves) {
  Log log;
  CollectionOptions o = quiet(&log);
  o.snapshot_points = 3;
  Collection c = Collection::create(path(), small, o);
  c.upsert({point(1, 1), point(2, 1)});
  c.remove({2});
  c.upsert({point(4, 1)});
  c.snapshot();  // comes after the automatic one, which was due after the second write
  EXPECT_TRUE(log.has("snapshot 2: done"));
  EXPECT_EQ(list_files(path()).snapshots, (Lsns{2, 3}));
}

TEST_F(CollectionTest, ReportsSyncsAndSnapshots) {
  std::mutex mutex;
  int reported_syncs = 0;
  std::vector<fs::path> snapshots;
  CollectionOptions o = quiet();
  o.on_sync = [&](std::chrono::nanoseconds took) {
    const std::scoped_lock lock(mutex);
    EXPECT_GE(took.count(), 0);
    ++reported_syncs;
  };
  int without_time = 0;
  o.on_snapshot = [&](const fs::path& file, std::optional<std::chrono::nanoseconds> took) {
    const std::scoped_lock lock(mutex);
    EXPECT_GT(took.value_or(std::chrono::nanoseconds(1)).count(), 0);
    without_time += took ? 0 : 1;
    EXPECT_TRUE(fs::exists(file));
    snapshots.push_back(file);
  };
  {
    Collection c = Collection::create(path(), small, o);
    c.snapshot();  // nothing new, so nothing to report
    c.upsert({point(1, 1)});
    c.snapshot();  // the log is synced already
    c.remove({1});
  }
  EXPECT_EQ(reported_syncs, 2);
  const fs::path snapshot = fs::absolute(path()) / snapshot_name(1);
  EXPECT_EQ(snapshots, std::vector{snapshot});
  EXPECT_EQ(without_time, 0);
  {
    const Collection again = Collection::open(path(), o);
  }
  EXPECT_EQ(snapshots, (std::vector{snapshot, snapshot}));  // perhaps nobody copied it yet
  EXPECT_EQ(without_time, 1);
}

TEST_F(CollectionTest, SearchWithStatsMatchesSearch) {
  Collection c = Collection::create(path(), small, quiet());
  Upsert points{point(1, 1), point(2, 2), point(3, 3)};
  points[1].tags = {{"lang", "en"}};
  c.upsert(points);
  const std::vector query{0.0F, 0.0F};
  const auto all = c.search_with_stats(query, 3, 10);
  ASSERT_EQ(all.neighbors.size(), 3U);
  EXPECT_EQ(all.neighbors.front().label, 1U);
  EXPECT_GT(all.stats.distance_computations, 0U);
  const auto tagged = c.search_with_stats(query, 3, 10, {{"lang", {"en"}}});
  ASSERT_EQ(tagged.neighbors.size(), 1U);
  EXPECT_EQ(tagged.neighbors.front().label, 2U);
  EXPECT_EQ(c.params().capacity, small.capacity);
}

TEST_F(CollectionTest, RestoresFromOnlyASnapshot) {
  const fs::path copy = path().parent_path() / snapshot_name(2);
  {
    Collection c = Collection::create(path(), small, quiet());
    c.upsert({point(1, 1), point(2, 2)});
    c.remove({1});
    c.snapshot();
    fs::copy_file(path() / snapshot_name(2), copy);
    c.upsert({point(9, 1)});  // after the copy, so it isn't in there
  }
  const fs::path restored = path().parent_path() / "restored";
  Collection::restore(copy, restored);
  EXPECT_THROW(Collection::restore(copy, restored), InvalidArgument);  // the name is taken
  {
    Collection c = Collection::open(restored, quiet());
    EXPECT_EQ(contents(c), "2:4 ");
    c.upsert({point(3, 1)});
    EXPECT_EQ(c.stats().last_lsn, 3U);
  }
  EXPECT_EQ(contents(Collection::open(restored, quiet())), "2:4 3:1 ");
}

TEST_F(CollectionTest, AnUnfinishedRestoreCanBeRepeated) {
  const fs::path copy = path().parent_path() / snapshot_name(7);
  vindex::Index(small).save(copy);
  fs::create_directory(path());
  vindex::server::write_segment(path(), 8, {}, posix_ops);  // killed before the snapshot
  EXPECT_THROW((void)Collection::open(path(), quiet()), FormatError);
  Collection::restore(copy, path());
  EXPECT_EQ(Collection::open(path(), quiet()).stats().last_lsn, 7U);
}

TEST_F(CollectionTest, RestoreRefusesWhatIsNotASnapshot) {
  const fs::path parent = path().parent_path();
  vindex::Index(small).save(parent / "other.vidx");
  EXPECT_THROW(Collection::restore(parent / "other.vidx", path()), InvalidArgument);

  fs::copy_file(parent / "other.vidx", parent / snapshot_name(1));
  auto bytes = read_bytes(parent / snapshot_name(1));
  bytes[bytes.size() / 2] ^= std::byte{1};
  write_bytes(parent / snapshot_name(1), bytes);
  EXPECT_THROW(Collection::restore(parent / snapshot_name(1), path()), FormatError);

  vindex::Index quantized(small);
  quantized.add(std::vector{1.0F, 2.0F}, 1);
  quantized.quantize(parent / "rows");
  quantized.save(parent / snapshot_name(2));
  EXPECT_THROW(Collection::restore(parent / snapshot_name(2), path()), InvalidArgument);
  EXPECT_THROW(Collection::restore(parent / snapshot_name(3), path()), IoError);
  EXPECT_FALSE(fs::exists(path()));  // nothing was created
}

TEST_F(CollectionTest, FallsBackToTheOlderSnapshot) {
  {
    Collection c = Collection::create(path(), small, quiet());
    c.upsert({point(1, 1), point(2, 2)});
    c.snapshot();
    c.upsert({point(1, 3)});
    c.snapshot();
    c.remove({2});
  }
  const fs::path newest = path() / snapshot_name(2);
  auto bytes = read_bytes(newest);
  bytes[bytes.size() / 2] ^= std::byte{1};
  write_bytes(newest, bytes);
  Log log;
  {
    Collection c = Collection::open(path(), quiet(&log));
    EXPECT_EQ(contents(c), "1:9 ");
    EXPECT_EQ(c.stats().snapshot_lsn, 1U);
    EXPECT_TRUE(log.has("damaged snapshot"));
    EXPECT_TRUE(fs::exists(newest.string() + ".damaged"));
    // The good old one must be kept, not the damaged one.
    c.upsert({point(5, 1)});
    c.snapshot();
    EXPECT_EQ(list_files(path()).snapshots, (Lsns{1, 4}));
  }
  EXPECT_EQ(reopened(), "1:9 5:1 ");
}

TEST_F(CollectionTest, IfADamagedSnapshotCannotBeSetAsideItOpensForSearches) {
  {
    Collection c = Collection::create(path(), small, quiet());
    c.upsert({point(1, 1)});
    c.snapshot();
  }
  write_bytes(path() / snapshot_name(1), {});
  FileOps ops = posix_ops;
  ops.rename = [](const char* from, const char* to) {
    if (std::string_view(to).ends_with(".damaged")) {
      errno = EIO;
      return -1;
    }
    return posix_ops.rename(from, to);
  };
  {
    Collection c = Collection::open(path(), quiet(), ops);
    EXPECT_EQ(contents(c), "1:1 ");
    EXPECT_THROW(c.upsert({point(2, 1)}), WritesStopped);
  }
  EXPECT_EQ(reopened(), "1:1 ");
}

TEST_F(CollectionTest, OpeningDeletesUnfinishedFiles) {
  (void)Collection::create(path(), small, quiet());
  for (const std::string& name :
       {snapshot_name(7) + ".tmp", segment_name(8) + ".tmp", std::string("notes.tmp")}) {
    std::ofstream(path() / name) << "x";
  }
  EXPECT_EQ(reopened(), "");
  EXPECT_FALSE(fs::exists(path() / (snapshot_name(7) + ".tmp")));
  EXPECT_FALSE(fs::exists(path() / (segment_name(8) + ".tmp")));
  EXPECT_TRUE(fs::exists(path() / "notes.tmp"));  // not ours
}

TEST_F(CollectionTest, ALongLogGetsASnapshotWithoutAnotherWrite) {
  {
    Collection c = Collection::create(path(), small, quiet());
    c.upsert({point(1, 1), point(2, 1), point(3, 1)});
  }
  CollectionOptions o = quiet();
  o.snapshot_points = 3;
  (void)Collection::open(path(), o);  // closing waits for it
  EXPECT_EQ(list_files(path()).snapshots, (Lsns{0, 1}));
}

TEST_F(CollectionTest, WithoutAGoodSnapshotItRefusesAndChangesNothing) {
  {
    Collection c = Collection::create(path(), small, quiet());
    c.upsert({point(1, 1)});
    c.snapshot();
  }
  for (const std::uint64_t lsn : {0U, 1U}) {
    write_bytes(path() / snapshot_name(lsn), {});
  }
  EXPECT_THROW((void)Collection::open(path(), quiet()), FormatError);
  EXPECT_EQ(list_files(path()).snapshots, (Lsns{0, 1}));
  EXPECT_THROW((void)Collection::create(path(), small, quiet()), InvalidArgument);
}

/// The error of opening the collection, or "".
std::string open_error(const fs::path& path) {
  try {
    const Collection c = Collection::open(path, quiet());
  } catch (const FormatError& e) {
    return e.what();
  }
  return "";
}

TEST_F(CollectionTest, AMissingOrDamagedSegmentRefuses) {
  {
    Collection c = Collection::create(path(), small, quiet());
    for (std::uint64_t id = 1; id <= 2; ++id) {
      c.upsert({point(id, 1)});
      c.snapshot();
    }
    c.upsert({point(3, 1)});
    c.upsert({point(4, 1)});
  }
  const fs::path last = path() / segment_name(3);
  const auto good = read_bytes(last);
  auto bad = good;
  bad[30] ^= std::byte{1};
  write_bytes(last, bad);
  EXPECT_NE(open_error(path()).find(segment_name(3) + ": byte 24: record 3 is damaged"),
            std::string::npos)
      << open_error(path());
  EXPECT_EQ(read_bytes(last), bad);  // left as it was
  fs::remove(last);
  EXPECT_NE(open_error(path()).find(segment_name(3) + " is missing"), std::string::npos);
  write_bytes(last, good);
  // The middle one is needed only for the older snapshot.
  fs::remove(path() / segment_name(2));
  EXPECT_EQ(open_error(path()), "");
  write_bytes(path() / snapshot_name(2), {});
  EXPECT_NE(open_error(path()).find(segment_name(2) + " is missing"), std::string::npos);
}

TEST_F(CollectionTest, ATornWriteAtAnyByteLosesOnlyItself) {
  {
    Collection c = Collection::create(path(), small, quiet());
    c.upsert({point(1, 1)});
    c.upsert({point(2, 1), point(3, 1)});
  }
  const fs::path last = path() / segment_name(1);
  const auto bytes = read_bytes(last);
  const std::size_t second = bytes.size() - (24 + 8 + (2 * 20));
  for (std::size_t size = second; size < bytes.size(); ++size) {
    write_bytes(last, std::span(bytes).first(size));
    ASSERT_EQ(reopened(), "1:1 ") << size;
    ASSERT_EQ(fs::file_size(last), second) << size;  // the torn end is gone
  }
}

TEST_F(CollectionTest, AFailedSnapshotDeletesNothingAndCanBeRepeated) {
  Collection c = Collection::create(path(), small, quiet());
  c.upsert({point(1, 1)});
  c.snapshot();
  c.upsert({point(2, 1)});
  // A directory in the place of the temporary file.
  const fs::path obstacle = path() / (snapshot_name(2) + ".tmp");
  fs::create_directory(obstacle);
  EXPECT_THROW(c.snapshot(), IoError);
  EXPECT_EQ(list_files(path()).snapshots, (Lsns{0, 1}));
  EXPECT_EQ(list_files(path()).segments, (Lsns{1, 2, 3}));
  c.upsert({point(3, 1)});  // goes on
  EXPECT_THROW(
      {
        fs::create_directory(path() / (snapshot_name(3) + ".tmp"));
        c.snapshot();
      },
      IoError);
  fs::remove(path() / (snapshot_name(3) + ".tmp"));
  c.snapshot();
  EXPECT_EQ(list_files(path()).snapshots, (Lsns{1, 3}));
  EXPECT_EQ(list_files(path()).segments, (Lsns{2, 3, 4}));
}

TEST_F(CollectionTest, AFullDiskDuringASnapshotDoesNotStopWrites) {
  Collection c = Collection::create(path(), small, quiet(), switched());
  c.upsert({point(1, 1)});
  disk_full = true;
  EXPECT_THROW(c.snapshot(), IoError);  // the new segment can't be written
  disk_full = false;
  EXPECT_EQ(list_files(path()).segments, Lsns{1});
  c.upsert({point(2, 1)});
  c.snapshot();
  EXPECT_EQ(list_files(path()).snapshots, (Lsns{0, 2}));
}

// ---- compaction ----

TEST_F(CollectionTest, CompactsAtTheRatioAndKeepsTheContents) {
  Log log;
  CollectionOptions o = quiet(&log);
  o.compact_ratio = 0.2;
  Collection c = Collection::create(path(), small, o);
  for (std::uint64_t id = 0; id < 9; ++id) {
    c.upsert({point(id, 1)});
  }
  c.upsert({point(8, 2)});  // 1 of 10
  c.snapshot();             // answered before the maintenance, so ask for something after it
  c.snapshot();
  EXPECT_EQ(c.stats().removed, 1U);
  c.remove({0});  // 2 of 10
  c.snapshot();
  c.snapshot();
  EXPECT_TRUE(log.has("compaction: done"));
  EXPECT_EQ(c.stats().removed, 0U);
  EXPECT_EQ(contents(c), "1:1 2:1 3:1 4:1 5:1 6:1 7:1 8:4 ");
}

/// Upserts, and tries again while the collection is being compacted.
int upsert_patiently(Collection& c, const Upsert& points) {
  for (int refused = 0;; ++refused) {
    try {
      c.upsert(points);
      return refused;
    } catch (const Unavailable&) {
      std::this_thread::sleep_for(1ms);
    }
  }
}

TEST_F(CollectionTest, CompactsWhenAWriteNeedsTheSlots) {
  IndexParams p = small;
  p.capacity = 4;
  {
    Collection c = Collection::create(path(), p, quiet());
    c.upsert({point(1, 1), point(2, 1), point(3, 1)});
    c.upsert({point(1, 2)});
    EXPECT_GT(upsert_patiently(c, {point(1, 3)}), 0);
    EXPECT_EQ(contents(c), "1:9 2:1 3:1 ");
    // Full, with nothing to gain from a compaction.
    upsert_patiently(c, {point(4, 1)});
    EXPECT_THROW(upsert_patiently(c, {point(5, 1)}), CollectionFull);
    EXPECT_THROW(upsert_patiently(c, {point(4, 2)}), CollectionFull);  // documented in ADR 0015
    EXPECT_THROW(upsert_patiently(c, Upsert(5, point(1, 1))), CollectionFull);
    c.remove({4});
    upsert_patiently(c, {point(5, 1)});
  }
  // The snapshot is from before all compactions, so repeating the log needs more than 4 slots.
  EXPECT_EQ(list_files(path()).snapshots, Lsns{0});
  EXPECT_EQ(reopened(), "1:9 2:1 3:1 5:1 ");
}

TEST_F(CollectionTest, DuringACompactionWritesAreRefusedAndSearchesContinue) {
  // The log callback runs on the writing thread, so blocking it holds the compaction.
  std::promise<void> started;
  std::promise<void> go_on;
  CollectionOptions o = quiet();
  o.compact_ratio = 0.5;
  o.log = [&, wait = go_on.get_future().share()](std::string_view line) {
    if (line.ends_with("compaction: started")) {
      started.set_value();
      wait.wait();
    }
  };
  Collection c = Collection::create(path(), small, o);
  c.upsert({point(1, 1), point(2, 1)});
  c.remove({1});
  started.get_future().wait();
  EXPECT_TRUE(c.stats().compacting);
  EXPECT_THROW(c.upsert({point(3, 1)}), Unavailable);
  EXPECT_THROW(c.remove({2}), Unavailable);
  EXPECT_EQ(contents(c), "2:1 ");
  go_on.set_value();
  upsert_patiently(c, {point(3, 1)});
  EXPECT_FALSE(c.stats().compacting);
  EXPECT_EQ(contents(c), "2:1 3:1 ");
}

// ---- threads ----

TEST_F(CollectionTest, ManyThreadsWriteAndSearchDuringSnapshotsAndCompactions) {
  CollectionOptions o = quiet();
  o.snapshot_points = 40;
  o.compact_ratio = 0.3;
  constexpr std::uint64_t writers = 4;
  constexpr std::uint64_t ids = 10;  // each writer has its own
  constexpr int rounds = 60;
  std::string expected;
  {
    Collection c = Collection::create(path(), small, o);
    std::atomic<bool> stop = false;
    std::vector<std::thread> searches;
    searches.reserve(2);
    for (int t = 0; t < 2; ++t) {
      searches.emplace_back([&] {
        while (!stop) {
          for (const auto& n : c.search(std::vector{0.0F, 0.0F}, 50, 50)) {
            // The distance is the square of the round that wrote it.
            EXPECT_TRUE(n.label < writers * ids && n.distance < rounds * rounds);
          }
          (void)c.stats();
        }
      });
    }
    std::vector<std::thread> threads;
    threads.reserve(writers);
    for (std::uint64_t w = 0; w < writers; ++w) {
      threads.emplace_back([&, w] {
        for (int r = 0; r < rounds; ++r) {
          upsert_patiently(
              c, {point((w * ids) + (static_cast<std::uint64_t>(r) % ids), static_cast<float>(r))});
        }
      });
    }
    for (auto& t : threads) {
      t.join();
    }
    stop = true;
    for (auto& t : searches) {
      t.join();
    }
    expected = contents(c);
    EXPECT_EQ(c.stats().size, writers * ids);
    EXPECT_GT(c.stats().snapshot_lsn, 0U);
  }
  EXPECT_EQ(reopened(), expected);
}

}  // namespace
