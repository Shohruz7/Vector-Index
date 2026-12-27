// Damaged files, kills during a save, and saves beside searches and inserts (ADR 0007).
#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <random>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "distance/distance.hpp"
#include "graph_invariants.hpp"
#include "index_core.hpp"
#include "index_files.hpp"
#include "index_internal.hpp"
#include "persist/format.hpp"
#include "persist/posix_file.hpp"
#include "temp_dir.hpp"
#include "vindex/error.hpp"
#include "vindex/filter.hpp"
#include "vindex/index.hpp"

namespace {

namespace fs = std::filesystem;
using vindex::FormatError;
using vindex::Index;
using vindex::IndexInternals;
using vindex::Matrix;
using vindex::Metric;
using vindex::test::check_invariants;
using vindex::test::index_diff;
using vindex::test::read_bytes;
using vindex::test::small_integers;
using vindex::test::TempDir;
using vindex::test::write_bytes;

constexpr std::size_t dims = 6;

/// Small, but with upper layers. Its files are a few KB. `tagged` also removes two vectors.
Index small_index(bool int8, const fs::path& scratch, std::size_t rows = 40, bool tagged = false) {
  Index index({.dims = dims, .m = 3, .ef_construction = 20, .capacity = 50});
  const Matrix<float> data = small_integers(rows, dims, 1);
  for (std::size_t i = 0; i < data.rows(); ++i) {
    if (tagged) {
      const std::vector<vindex::Tag> tags{{.key = "third", .value = i % 3},
                                          {.key = "third", .value = i == 7 ? "seven" : ""}};
      index.add(data.row(i), 1000 + i, tags);
    } else {
      index.add(data.row(i), 1000 + i);
    }
  }
  if (tagged) {
    index.remove(1037);
    index.remove(1033);
    index.add(std::vector<float>(dims, 100.0F), 1033);
  }
  if (int8) {
    index.quantize(scratch);
  }
  return index;
}

// ---- damage ----

class SavedFile : public testing::TestWithParam<bool> {};
INSTANTIATE_TEST_SUITE_P(Encodings, SavedFile, testing::Bool(),
                         [](const auto& param) { return param.param ? "int8" : "f32"; });

/// The part of a file that must be named when byte `at` is damaged. Padding belongs to the section
/// after it.
std::string part_at(const vindex::persist::Header& header, std::size_t at) {
  if (at < vindex::persist::header_bytes) {
    return "header: ";
  }
  for (const vindex::persist::Section& s : header.sections) {
    if (at < s.offset + s.length) {
      return "section '" + std::string(to_string(s.id)) + "': ";
    }
  }
  return "past the end";
}

/// "" if opening `bytes` throws a FormatError that names the file and `part`.
std::string load_error(const fs::path& path, std::span<const std::byte> bytes,
                       const std::string& part, Index (*open)(const fs::path&) = &Index::load) {
  write_bytes(path, bytes);
  try {
    (void)open(path);
  } catch (const FormatError& e) {
    const std::string_view what = e.what();
    return what.starts_with(path.string() + ": " + part) ? "" : "message: " + std::string(what);
  }
  return "it loaded";
}

TEST_P(SavedFile, EveryFlippedByteIsDetected) {
  const TempDir dir;
  small_index(GetParam(), dir.file("scratch"), 15, true).save(dir.file("a.vidx"));
  auto bytes = read_bytes(dir.file("a.vidx"));
  const auto header = vindex::persist::decode_header(bytes, "a.vidx");
  ASSERT_GT(Index::load(dir.file("a.vidx")).stats().top_level, 0U);  // every section has bytes
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    const std::byte flip{static_cast<unsigned char>(1U << (i % 8))};
    bytes[i] ^= flip;
    ASSERT_EQ(load_error(dir.file("bad.vidx"), bytes, part_at(header, i)), "") << "byte " << i;
    bytes[i] ^= flip;
  }
}

TEST_P(SavedFile, AMappedOpenDetectsEveryFlippedByteOutsideTheRows) {
  const TempDir dir;
  small_index(GetParam(), dir.file("scratch"), 15, true).save(dir.file("a.vidx"));
  auto bytes = read_bytes(dir.file("a.vidx"));
  const auto header = vindex::persist::decode_header(bytes, "a.vidx");
  const auto rows = header.section(vindex::persist::SectionId::vectors);
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    const bool in_rows = i >= rows.offset && i < rows.offset + rows.length;
    const std::byte flip{static_cast<unsigned char>(1U << (i % 8))};
    bytes[i] ^= flip;
    ASSERT_EQ(load_error(dir.file("bad.vidx"), bytes, part_at(header, i), &Index::open_mmap),
              in_rows ? "it loaded" : "")
        << "byte " << i;
    bytes[i] ^= flip;
  }
}

TEST_P(SavedFile, EveryTruncationIsDetected) {
  const TempDir dir;
  small_index(GetParam(), dir.file("scratch"), 15, true).save(dir.file("a.vidx"));
  const auto bytes = read_bytes(dir.file("a.vidx"));
  for (std::size_t size = 0; size < bytes.size(); ++size) {
    const auto cut = std::span(bytes).first(size);
    ASSERT_EQ(load_error(dir.file("bad.vidx"), cut, "header: "), "") << "cut to " << size;
    ASSERT_EQ(load_error(dir.file("bad.vidx"), cut, "header: ", &Index::open_mmap), "")
        << "cut to " << size;
  }
}

// ---- files of every version must stay readable, and save() must still write version 2 ----

fs::path fixture(int version, bool int8) {
  return fs::path(VINDEX_SOURCE_DIR) / "tests" / "data" /
         ("index-v" + std::to_string(version) + (int8 ? "-int8.vidx" : "-f32.vidx"));
}

TEST_P(SavedFile, Version1FixtureLoads) {
  const TempDir dir;
  const Index index = small_index(GetParam(), dir.file("scratch"));
  const Index loaded = Index::load(fixture(1, GetParam()));
  EXPECT_EQ(index_diff(index, loaded, small_integers(20, dims, 2)), "");
  EXPECT_EQ(index_diff(index, Index::open_mmap(fixture(1, GetParam())), small_integers(5, dims, 2)),
            "");
  const auto found = loaded.search(small_integers(1, dims, 2).row(0), 3, 50, GetParam() ? 50 : 0);
  ASSERT_EQ(found.size(), 3U);
  EXPECT_EQ(found[0].label, 1037U);
  EXPECT_EQ(found[0].distance, 19.0F);
  EXPECT_EQ(found[1].label, 1033U);
  EXPECT_EQ(found[1].distance, 38.0F);
  EXPECT_EQ(found[2].label, 1034U);
  EXPECT_EQ(found[2].distance, 54.0F);
  // Saving it again writes version 2.
  index.save(dir.file("a.vidx"));
  loaded.save(dir.file("b.vidx"));
  EXPECT_EQ(read_bytes(dir.file("a.vidx")), read_bytes(dir.file("b.vidx")));
}

// To create the files for a new format version: VINDEX_WRITE_FIXTURES=1 vindex_tests
// --gtest_filter='*Version2Fixture*'. Never overwrite those of a frozen version. Version 2 is
// frozen when M9b merges (ADR 0007, Amendment 1).
TEST_P(SavedFile, Version2FixtureLoadsAndIsStillWhatSaveWrites) {
  const fs::path path = fixture(2, GetParam());
  const TempDir dir;
  // 1037 would be the best result, and 1033 is added back with another vector.
  const Index index = small_index(GetParam(), dir.file("scratch"), 40, true);
  if (std::getenv("VINDEX_WRITE_FIXTURES") != nullptr) {  // NOLINT(concurrency-mt-unsafe)
    index.save(path);
  }
  const Index loaded = Index::load(path);
  EXPECT_EQ(loaded.size(), 39U);
  EXPECT_EQ(loaded.removed(), 2U);
  EXPECT_EQ(index_diff(index, loaded, small_integers(20, dims, 2)), "");
  const auto found = loaded.search(small_integers(1, dims, 2).row(0), 1, 50, GetParam() ? 50 : 0);
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].label, 1034U);
  EXPECT_EQ(found[0].distance, 54.0F);
  const auto third = loaded.search_filtered(small_integers(1, dims, 2).row(0), 50, 50,
                                            {{"third", {std::uint64_t{1}}}});
  EXPECT_EQ(third.size(), 12U);  // of 13: 1037 is removed
  EXPECT_TRUE(
      std::ranges::all_of(third, [](const auto& f) noexcept { return (f.label - 1000) % 3 == 1; }));
  std::vector<std::uint64_t> nearest;  // also in python/tests/test_index.py
  for (const auto& f : loaded.search_filtered(std::vector<float>(dims, 0.0F), 5, 50,
                                              {{"third", {std::uint64_t{1}}}})) {
    nearest.push_back(f.label);
  }
  EXPECT_EQ(nearest, (std::vector<std::uint64_t>{1013, 1007, 1016, 1019, 1022}));
  EXPECT_EQ(loaded.search_filtered(std::vector<float>(dims, 0.0F), 9, 9, {{"third", {"seven"}}})
                .front()
                .label,
            1007U);
  index.save(dir.file("a.vidx"));
  EXPECT_EQ(read_bytes(dir.file("a.vidx")), read_bytes(path));
}

// ---- a kill during a save ----

TEST(SaveCrash, AKillLeavesTheOldOrTheNewFile) {
  const TempDir dir;
  const fs::path path = dir.file("a.vidx");
  const Index a = small_index(false, {});
  Index b({.dims = dims, .capacity = 3000});
  b.add_batch(small_integers(2000, dims, 3));
  b.save(path);
  const auto bytes_b = read_bytes(path);
  a.save(path);
  const auto bytes_a = read_bytes(path);

  constexpr int kills = 100;
  int left_a = 0;
  int left_b = 0;
  int mid_save = 0;
  bool a_is_there = true;
  // The longest delay before a kill, for replacing a and for replacing b. It grows when the save
  // didn't finish and shrinks when it did, so on any machine about half of the kills come early.
  std::array<double, 2> longest_us{1000, 1000};
  std::mt19937 rng(1);  // NOLINT(cert-msc32-c,cert-msc51-cpp): fixed seed on purpose
  for (int i = 0; i < kills; ++i) {
    fs::remove(dir.file("a.vidx.tmp"));  // so that mid_save counts only this child's
    const pid_t child = ::fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
      try {
        (a_is_there ? b : a).save(path);
        while (true) {
          ::pause();
        }
      } catch (...) {
        ::_exit(1);
      }
    }
    double& longest = longest_us.at(a_is_there ? 0 : 1);
    std::this_thread::sleep_for(std::chrono::duration<double, std::micro>(
        std::uniform_real_distribution<double>(0, longest)(rng)));
    ASSERT_EQ(::kill(child, SIGKILL), 0);
    int status = 0;
    ASSERT_EQ(::waitpid(child, &status, 0), child);
    ASSERT_TRUE(WIFSIGNALED(status)) << "a save failed in the child";

    mid_save += fs::exists(dir.file("a.vidx.tmp")) ? 1 : 0;
    const auto bytes = read_bytes(path);
    ASSERT_TRUE(bytes == bytes_a || bytes == bytes_b) << "kill " << i;
    const bool finished = (bytes == bytes_a) != a_is_there;
    longest *= finished ? 0.7 : 1.4;
    a_is_there = bytes == bytes_a;
    (a_is_there ? left_a : left_b) += 1;
    ASSERT_EQ(Index::load(path).size(), a_is_there ? a.size() : b.size());
  }
  RecordProperty("mid_save", mid_save);
  RecordProperty("left_b", left_b);
  // The test proves nothing unless the kills hit running saves.
  EXPECT_GT(mid_save, kills / 10);
  EXPECT_GT(left_a, 0);
  EXPECT_GT(left_b, 0);
  a.save(path);  // over whatever the last kill left
  EXPECT_EQ(read_bytes(path), bytes_a);
  EXPECT_FALSE(fs::exists(dir.file("a.vidx.tmp")));
}

// ---- concurrency (also under TSan) ----

TEST(SaveConcurrency, ManyThreadsSearchOneMappedIndex) {
  const TempDir dir;
  for (const bool int8 : {false, true}) {
    const Index index = small_index(int8, dir.file("scratch"));
    index.save(dir.file("a.vidx"));
    const Index mapped = Index::open_mmap(dir.file("a.vidx"));
    const Matrix<float> queries = small_integers(20, dims, 7);
    std::array<std::string, 4> diffs;
    {
      std::vector<std::jthread> threads;
      threads.reserve(diffs.size());
      for (std::string& diff : diffs) {
        threads.emplace_back([&] { diff = index_diff(index, mapped, queries); });
      }
    }
    for (const std::string& diff : diffs) {
      EXPECT_EQ(diff, "");
    }
  }
}

/// Searches for data.row(0) and compares every distance with the exact one.
template <class AnyIndex>
std::string search_error(const AnyIndex& index, const Matrix<float>& data) {
  const auto found = index.search(data.row(0), 5, 20);
  if (found.size() != 5) {
    return "wrong number of results";
  }
  for (const auto& f : found) {
    if (f.label >= data.rows() ||
        f.distance != vindex::distance::distance(Metric::l2, data.row(0), data.row(f.label))) {
      return "wrong distance for label " + std::to_string(f.label);
    }
  }
  return {};
}

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): FileOps takes no context
std::atomic<int> searches_done = 0;
std::atomic<int> searches_during_the_save = 0;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

TEST(SaveConcurrency, ASearchFinishesWhileASaveIsStuck) {
  const TempDir dir;
  const Matrix<float> data = small_integers(200, dims, 4);
  vindex::detail::IndexCore<vindex::DefaultGraph> index({.dims = dims, .capacity = 200});
  index.add_batch(data, 1);
  vindex::persist::FileOps slow = vindex::persist::posix_ops;
  slow.sync = [](int fd) {  // the save holds its lock here until three searches have finished
    const int before = searches_done;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (searches_done < before + 3 && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    searches_during_the_save = searches_done - before;
    return vindex::persist::posix_ops.sync(fd);
  };
  const std::jthread searcher([&](const std::stop_token& stop) {
    while (!stop.stop_requested()) {
      ASSERT_EQ(search_error(index, data), "");
      ++searches_done;
    }
  });
  index.save(dir.file("a.vidx"), slow);
  EXPECT_GE(searches_during_the_save, 3);
}

TEST(SaveConcurrency, SearchesAndInsertsContinueDuringSaves) {
  const TempDir dir;
  constexpr std::size_t rows = 1500;
  const Matrix<float> data = small_integers(rows, dims, 4);
  Index index({.dims = dims, .m = 4, .ef_construction = 20, .capacity = rows});
  for (std::size_t i = 0; i < 100; ++i) {
    index.add(data.row(i), i);
  }
  std::atomic<std::size_t> next = 100;
  std::vector<std::jthread> threads;
  threads.reserve(3);
  for (int t = 0; t < 2; ++t) {
    threads.emplace_back([&] {
      for (std::size_t i = next++; i < rows; i = next++) {
        index.add(data.row(i), i);
      }
    });
  }
  threads.emplace_back([&](const std::stop_token& stop) {  // stopped by the destructor too
    while (!stop.stop_requested()) {
      ASSERT_EQ(search_error(index, data), "");
    }
  });
  std::size_t last = 0;
  for (int i = 0; i < 10; ++i) {
    index.save(dir.file("a.vidx"));
    const Index loaded = Index::load(dir.file("a.vidx"));
    ASSERT_EQ(check_invariants(IndexInternals::graph(loaded), true), "");
    ASSERT_GE(loaded.size(), std::max<std::size_t>(last, 100));
    last = loaded.size();
  }
  threads.clear();  // stops the searches and joins
  index.save(dir.file("a.vidx"));
  EXPECT_EQ(index_diff(index, Index::load(dir.file("a.vidx")), small_integers(5, dims, 5)), "");
}

// ---- memory() beside a long save ----

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): FileOps takes no context
std::atomic<bool> save_waits = false;
std::atomic<bool> save_is_running = false;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

TEST(IndexMemory, DoesNotWaitForASave) {
  const TempDir dir;
  vindex::detail::IndexCore<vindex::DefaultGraph> index({.dims = 2, .capacity = 4});
  index.add(std::vector<float>{1, 2}, 7);
  vindex::persist::FileOps ops = vindex::persist::posix_ops;
  ops.sync = [](int) {
    save_is_running = true;
    save_is_running.notify_all();
    save_waits.wait(true);
    return 0;
  };
  save_waits = true;
  auto saving = std::async(std::launch::async, [&] { index.save(dir.file("i.vidx"), ops); });
  save_is_running.wait(false);
  auto memory = std::async(std::launch::async, [&] { return index.memory(); });
  EXPECT_EQ(memory.wait_for(std::chrono::seconds(10)), std::future_status::ready);
  save_waits = false;
  save_waits.notify_all();
  saving.get();
  EXPECT_GT(memory.get().link_bytes, 0U);
}

}  // namespace
