// Index::save and Index::load (ADR 0007).
#include <gtest/gtest.h>
#include <rapidcheck/gtest.h>
#include <sys/resource.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "../fuzz/restamp.hpp"
#include "filter/tag_index.hpp"
#include "graph_compare.hpp"
#include "graph_invariants.hpp"
#include "hnsw_case.hpp"
#include "index_files.hpp"
#include "index_internal.hpp"
#include "persist/format.hpp"
#include "persist/index_file.hpp"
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
using vindex::IndexParams;
using vindex::InvalidArgument;
using vindex::IoError;
using vindex::Matrix;
using vindex::Metric;
using vindex::no_label;
using vindex::persist::FileOps;
using vindex::persist::get;
using vindex::persist::IndexFile;
using vindex::persist::no_id;
using vindex::persist::posix_ops;
using vindex::persist::put;
using vindex::persist::SectionId;
using vindex::test::check_invariants;
using vindex::test::index_diff;
using vindex::test::read_bytes;
using vindex::test::small_integers;
using vindex::test::TempDir;
using vindex::test::write_bytes;

constexpr std::size_t n = 300;
constexpr std::size_t dims = 12;

Index build(Metric metric, bool int8, const fs::path& scratch, std::size_t rows = n) {
  Index index({.dims = dims, .metric = metric, .m = 4, .ef_construction = 40, .capacity = n + 20});
  const Matrix<float> data = small_integers(rows, dims, 1);
  for (std::size_t i = 0; i < rows; ++i) {
    index.add(data.row(i), (i * 7) + 3);  // labels that differ from the ids
  }
  if (int8) {
    index.quantize(scratch);
  }
  return index;
}

// ---- round trips ----

class SaveLoad : public testing::TestWithParam<std::tuple<Metric, bool>> {};

INSTANTIATE_TEST_SUITE_P(All, SaveLoad,
                         testing::Combine(testing::Values(Metric::l2, Metric::inner_product,
                                                          Metric::cosine),
                                          testing::Bool()),
                         [](const auto& param) {
                           return std::string(to_string(std::get<0>(param.param))) +
                                  (std::get<1>(param.param) ? "_int8" : "_f32");
                         });

TEST_P(SaveLoad, AReloadedIndexIsTheSame) {
  const auto [metric, int8] = GetParam();
  const TempDir dir;
  const Index index = build(metric, int8, dir.file("scratch"));
  index.save(dir.file("a.vidx"));
  const Index loaded = Index::load(dir.file("a.vidx"));
  EXPECT_EQ(index_diff(index, loaded, small_integers(30, dims, 2)), "");
  EXPECT_EQ(check_invariants(IndexInternals::graph(loaded)), "");
  EXPECT_EQ(loaded.memory().f32_heap_bytes, index.memory().f32_heap_bytes);
  EXPECT_EQ(loaded.memory().f32_file_bytes, index.memory().f32_file_bytes);
  EXPECT_EQ(loaded.memory().code_bytes, index.memory().code_bytes);
}

TEST_P(SaveLoad, SavingAgainGivesTheSameBytes) {
  const auto [metric, int8] = GetParam();
  const TempDir dir;
  const fs::path a = dir.file("a.vidx");
  const Index index = build(metric, int8, dir.file("scratch"));
  index.save(a);
  const auto first = read_bytes(a);
  index.save(a);
  EXPECT_EQ(read_bytes(a), first);
  // Over the file it was loaded from (and, for int8, still maps).
  const Index loaded = Index::load(a);
  loaded.save(a);
  EXPECT_EQ(read_bytes(a), first);
  EXPECT_EQ(index_diff(index, loaded, small_integers(5, dims, 2)), "");
}

TEST_P(SaveLoad, OnlyAnF32IndexAcceptsInsertsAfterwards) {
  const auto [metric, int8] = GetParam();
  const TempDir dir;
  build(metric, int8, dir.file("scratch")).save(dir.file("a.vidx"));
  Index loaded = Index::load(dir.file("a.vidx"));
  const Matrix<float> more = small_integers(1, dims, 3);
  if (int8) {
    EXPECT_THROW(loaded.add(more.row(0), 1), InvalidArgument);
    return;
  }
  EXPECT_THROW(loaded.add(more.row(0), 3), InvalidArgument);  // the first vector's label
  loaded.add(more.row(0), 1);
  EXPECT_EQ(loaded.size(), n + 1);
  EXPECT_EQ(check_invariants(IndexInternals::graph(loaded)), "");
}

// ---- open_mmap ----

TEST_P(SaveLoad, AMappedIndexIsTheSame) {
  const auto [metric, int8] = GetParam();
  const TempDir dir;
  const Index index = build(metric, int8, dir.file("scratch"));
  index.save(dir.file("a.vidx"));
  const Index mapped = Index::open_mmap(dir.file("a.vidx"));
  const Matrix<float> queries = small_integers(30, dims, 2);
  EXPECT_EQ(index_diff(index, mapped, queries), "");
  EXPECT_EQ(check_invariants(IndexInternals::graph(mapped)), "");
  const auto a = index.search_with_stats(queries.row(0), 10, 30);
  const auto b = mapped.search_with_stats(queries.row(0), 10, 30);
  EXPECT_TRUE(vindex::test::same(a.neighbors, b.neighbors));
  EXPECT_EQ(a.stats.distance_computations, b.stats.distance_computations);
  EXPECT_EQ(a.stats.hops_per_layer, b.stats.hops_per_layer);

  const vindex::IndexMemory memory = mapped.memory();
  EXPECT_EQ(memory.f32_heap_bytes, 0U);
  EXPECT_EQ(memory.f32_file_bytes, n * 16 * sizeof(float));  // rows of 12 are padded to 16
  EXPECT_EQ(memory.code_bytes, index.memory().code_bytes);
}

TEST_P(SaveLoad, AMappedIndexIsReadOnly) {
  const auto [metric, int8] = GetParam();
  const TempDir dir;
  const Index index = build(metric, int8, dir.file("scratch"));
  index.save(dir.file("a.vidx"));
  Index mapped = Index::open_mmap(dir.file("a.vidx"));
  const Matrix<float> more = small_integers(2, dims, 3);
  EXPECT_THROW(mapped.add(more.row(0), 1), InvalidArgument);
  EXPECT_THROW(mapped.add_batch(more), InvalidArgument);
  EXPECT_THROW(mapped.quantize(dir.file("q")), InvalidArgument);
  EXPECT_FALSE(fs::exists(dir.file("q")));
  EXPECT_EQ(index_diff(index, mapped, small_integers(5, dims, 2)), "");
}

TEST_P(SaveLoad, AMappedIndexSurvivesItsFileBeingReplaced) {
  const auto [metric, int8] = GetParam();
  const TempDir dir;
  const fs::path a = dir.file("a.vidx");
  const Matrix<float> queries = small_integers(10, dims, 2);
  const Index index = build(metric, int8, dir.file("scratch"));
  index.save(a);
  const auto first = read_bytes(a);
  const Index mapped = Index::open_mmap(a);
  mapped.save(a);  // over its own file
  EXPECT_EQ(read_bytes(a), first);
  EXPECT_EQ(index_diff(index, mapped, queries), "");
  build(metric, false, {}, 20).save(a);  // by another index
  EXPECT_NE(read_bytes(a), first);
  EXPECT_EQ(index_diff(index, mapped, queries), "");
  mapped.save(dir.file("b.vidx"));
  EXPECT_EQ(read_bytes(dir.file("b.vidx")), first);
}

// A crash can leave a complete `<path>.tmp`. Someone may open that and save it to `path`, which
// writes a `<path>.tmp` of its own.
TEST_P(SaveLoad, AnIndexOpenedFromALeftoverTmpCanBeSaved) {
  const auto [metric, int8] = GetParam();
  const TempDir dir;
  build(metric, int8, dir.file("scratch")).save(dir.file("a.vidx.tmp"));
  const auto bytes = read_bytes(dir.file("a.vidx.tmp"));
  Index::open_mmap(dir.file("a.vidx.tmp")).save(dir.file("a.vidx"));
  EXPECT_EQ(read_bytes(dir.file("a.vidx")), bytes);
  EXPECT_FALSE(fs::exists(dir.file("a.vidx.tmp")));
}

// open_mmap() doesn't check the f32 rows, so searches must cope with anything in them.
TEST_P(SaveLoad, DamagedRowsInAMappedIndexAreHarmless) {
  const auto [metric, int8] = GetParam();
  const TempDir dir;
  const fs::path path = dir.file("a.vidx");
  build(metric, int8, dir.file("scratch")).save(path);
  auto bytes = read_bytes(path);
  const auto rows = vindex::persist::decode_header(bytes, "a").section(SectionId::vectors);
  using Limits = std::numeric_limits<float>;
  const std::array<float, 5> bad{Limits::quiet_NaN(), Limits::infinity(), -Limits::infinity(),
                                 Limits::max(), Limits::lowest()};
  for (std::size_t i = 0; i < rows.length / sizeof(float); i += 3) {
    put(std::span(bytes), rows.offset + (i * sizeof(float)), bad.at((i / 3) % bad.size()));
  }
  write_bytes(path, bytes);
  EXPECT_THROW((void)Index::load(path), FormatError);
  const Index mapped = Index::open_mmap(path);
  const Matrix<float> queries = small_integers(20, dims, 2);
  for (std::size_t q = 0; q < queries.rows(); ++q) {
    for (const std::size_t ef : {std::size_t{1}, std::size_t{30}, std::size_t{1000}}) {
      const auto found = mapped.search(queries.row(q), 10, ef, int8 ? 50 : 0);
      ASSERT_EQ(found.size(), 10U);
      for (std::size_t i = 0; i < found.size(); ++i) {
        ASSERT_FALSE(std::isnan(found[i].distance));
        ASSERT_TRUE(i == 0 || found[i - 1].distance <= found[i].distance);
      }
    }
  }

  // Saving it would give the damaged rows a correct checksum.
  build(metric, false, {}, 5).save(dir.file("b.vidx"));
  const auto before = read_bytes(dir.file("b.vidx"));
  try {
    mapped.save(dir.file("b.vidx"));
    ADD_FAILURE() << "saved damaged rows";
  } catch (const FormatError& e) {
    EXPECT_TRUE(std::string_view(e.what()).starts_with(path.string() + ": section 'vectors': "))
        << e.what();
  }
  EXPECT_EQ(read_bytes(dir.file("b.vidx")), before);
  EXPECT_FALSE(fs::exists(dir.file("b.vidx.tmp")));
}

// A few damaged rows don't disturb the others: a NaN that reached the sort could.
TEST_P(SaveLoad, UndamagedRowsOfAMappedIndexKeepTheirDistances) {
  const auto [metric, int8] = GetParam();
  const TempDir dir;
  const fs::path path = dir.file("a.vidx");
  const Index index = build(metric, int8, dir.file("scratch"));
  index.save(path);
  auto bytes = read_bytes(path);
  const auto rows = vindex::persist::decode_header(bytes, "a").section(SectionId::vectors);
  const std::size_t row_bytes = rows.length / n;
  for (std::size_t id = 0; id < n; id += 10) {
    for (std::size_t d = 0; d < dims; ++d) {
      put(std::span(bytes), rows.offset + (id * row_bytes) + (d * sizeof(float)),
          std::numeric_limits<float>::quiet_NaN());
    }
  }
  write_bytes(path, bytes);
  const Index mapped = Index::open_mmap(path);
  const auto is_good = [](const vindex::Neighbor& r) { return (r.label - 3) / 7 % 10 != 0; };
  const Matrix<float> queries = small_integers(20, dims, 2);
  for (std::size_t q = 0; q < queries.rows(); ++q) {
    auto expected = index.search(queries.row(q), n, n, int8 ? n : 0);
    ASSERT_EQ(expected.size(), n);
    std::erase_if(expected, [&](const auto& r) { return !is_good(r); });
    const auto found = mapped.search(queries.row(q), n, n, int8 ? n : 0);
    ASSERT_EQ(found.size(), n);
    for (std::size_t i = 0; i < found.size(); ++i) {  // the damaged ones come last
      ASSERT_EQ(is_good(found[i]), i < expected.size());
      if (i < expected.size()) {
        ASSERT_EQ(found[i].distance, expected[i].distance);
      } else {
        ASSERT_EQ(found[i].distance, std::numeric_limits<float>::infinity());
      }
    }
  }
}

TEST(SaveLoadF32, AnEmptyMappedIndex) {
  const TempDir dir;
  Index({.dims = 3, .capacity = 5}).save(dir.file("a.vidx"));
  Index mapped = Index::open_mmap(dir.file("a.vidx"));
  const Matrix<float> data = small_integers(1, 3, 1);
  EXPECT_TRUE(mapped.search(data.row(0), 1, 10).empty());
  EXPECT_THROW(mapped.add(data.row(0), 1), InvalidArgument);
  mapped.save(dir.file("b.vidx"));
  EXPECT_EQ(read_bytes(dir.file("a.vidx")), read_bytes(dir.file("b.vidx")));
}

TEST(SaveLoadF32, BuildingOnGivesTheSameGraphAsNeverStopping) {
  const TempDir dir;
  const Matrix<float> data = small_integers(n, dims, 1);
  const IndexParams params{.dims = dims, .m = 4, .ef_construction = 40, .capacity = n};
  Index whole(params);
  Index half(params);
  for (std::size_t i = 0; i < n; ++i) {
    whole.add(data.row(i), i);
    if (i < n / 2) {
      half.add(data.row(i), i);
    }
  }
  half.save(dir.file("half.vidx"));
  Index resumed = Index::load(dir.file("half.vidx"));
  for (std::size_t i = n / 2; i < n; ++i) {
    resumed.add(data.row(i), i);
  }
  EXPECT_EQ(vindex::test::graph_diff(IndexInternals::graph(whole), IndexInternals::graph(resumed),
                                     data, {}),
            "");
}

TEST(SaveLoadF32, AnEmptyIndexCanBeFilledAfterwards) {
  const TempDir dir;
  Index({.dims = 3, .capacity = 5}).save(dir.file("a.vidx"));
  Index loaded = Index::load(dir.file("a.vidx"));
  EXPECT_EQ(loaded.size(), 0U);
  EXPECT_EQ(loaded.capacity(), 5U);
  const Matrix<float> data = small_integers(5, 3, 1);
  EXPECT_TRUE(loaded.search(data.row(0), 1, 10).empty());
  loaded.add_batch(data);
  EXPECT_EQ(loaded.size(), 5U);
  EXPECT_EQ(check_invariants(IndexInternals::graph(loaded)), "");
}

TEST(SaveLoadF32, ASingleVector) {
  const TempDir dir;
  build(Metric::l2, false, {}, 1).save(dir.file("a.vidx"));
  const Index loaded = Index::load(dir.file("a.vidx"));
  const auto found = loaded.search(small_integers(1, dims, 1).row(0), 3, 10);
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].label, 3U);
  EXPECT_EQ(found[0].distance, 0.0F);
}

RC_GTEST_PROP(SaveLoadProperty, RandomIndexesSurviveTheRoundTrip, ()) {
  const vindex::test::Case c = vindex::test::gen_case();
  Index index({.dims = c.dims,
               .metric = c.metric,
               .m = c.m,
               .ef_construction = c.ef_construction,
               .capacity = c.n + 1,
               .seed = c.seed});
  index.add_batch(c.data);
  const TempDir dir;
  if (*rc::gen::arbitrary<bool>()) {
    index.quantize(dir.file("scratch"));
  }
  index.save(dir.file("a.vidx"));
  const Index loaded = Index::load(dir.file("a.vidx"));
  Matrix<float> queries(1, c.dims);
  std::ranges::copy(c.data.row(0), queries.row(0).begin());
  RC_ASSERT(index_diff(index, loaded, queries).empty());
  RC_ASSERT(check_invariants(IndexInternals::graph(loaded)).empty());
  RC_ASSERT(index_diff(index, Index::open_mmap(dir.file("a.vidx")), queries).empty());
}

// An insert that fails beside others leaves an id that is admitted but never linked.
TEST(SaveLoadF32, AnUnusedIdStaysUnusedAndItsLabelIsFree) {
  const TempDir dir;
  const IndexParams params{.dims = dims, .m = 4, .ef_construction = 40, .capacity = 20};
  const Matrix<float> data = small_integers(20, dims, 1);
  vindex::DefaultGraph graph(vindex::detail::graph_params(params));
  constexpr std::uint32_t gap = 3;  // has a level above 0, which the file must not keep
  std::vector<std::uint64_t> labels;
  for (std::uint32_t id = 0; id < 10; ++id) {
    id == gap ? graph.admit(id) : graph.insert(id, data);
    labels.push_back(100 + id);
  }
  vindex::persist::IndexImage image{.params = params,
                                    .graph = &graph,
                                    .count = 10,
                                    .rows = data.data().first(10 * data.stride()),
                                    .codes = {},
                                    .labels = labels,
                                    .tombstones = {std::uint64_t{1} << gap}};
  vindex::persist::write_index(dir.file("bad.vidx"), image);
  try {
    (void)Index::load(dir.file("bad.vidx"));
    ADD_FAILURE() << "loaded a file with a tombstone on an unused id";
  } catch (const FormatError& e) {
    EXPECT_NE(std::string_view(e.what()).find("unused id 3 is marked as removed"),
              std::string_view::npos)
        << e.what();
  }
  image.tombstones.clear();
  vindex::filter::TagIndex tags(params.capacity);
  tags.add(gap, std::vector<vindex::Tag>{{.key = "a", .value = "b"}});
  image.tags = &tags;
  vindex::persist::write_index(dir.file("bad.vidx"), image);
  EXPECT_THROW((void)Index::load(dir.file("bad.vidx")), FormatError);
  image.tags = nullptr;
  vindex::persist::write_index(dir.file("a.vidx"), image);

  ASSERT_GT(graph.level(gap), 0U);
  Index loaded = Index::load(dir.file("a.vidx"));
  EXPECT_EQ(loaded.size(), 9U);
  EXPECT_EQ(loaded.stats().size, 9U);
  EXPECT_EQ(index_diff(loaded, Index::open_mmap(dir.file("a.vidx")), data), "");
  for (const auto& found : loaded.search(data.row(gap), 10, 100)) {
    EXPECT_NE(found.label, 100 + gap);
  }
  loaded.save(dir.file("b.vidx"));
  EXPECT_EQ(read_bytes(dir.file("a.vidx")), read_bytes(dir.file("b.vidx")));
  loaded.add(data.row(gap), 100 + gap);
  EXPECT_THROW(loaded.add(data.row(7), 107), InvalidArgument);  // that one is in use
  EXPECT_EQ(loaded.search(data.row(gap), 1, 100).front().label, 100 + gap);
  EXPECT_EQ(check_invariants(IndexInternals::graph(loaded)), "");
}

// ---- failures ----

TEST(SaveLoadErrors, AFailedSaveKeepsTheOldFile) {
  const TempDir dir;
  const fs::path path = dir.file("a.vidx");
  build(Metric::l2, false, {}, 5).save(path);
  const auto before = read_bytes(path);
  const Index big = build(Metric::l2, false, {});

  rlimit old{};
  ASSERT_EQ(getrlimit(RLIMIT_FSIZE, &old), 0);
  auto* const old_handler = std::signal(SIGXFSZ, SIG_IGN);
  rlimit small = old;
  small.rlim_cur = 8192;
  ASSERT_EQ(setrlimit(RLIMIT_FSIZE, &small), 0);
  EXPECT_THROW(big.save(path), IoError);
  ASSERT_EQ(setrlimit(RLIMIT_FSIZE, &old), 0);
  (void)std::signal(SIGXFSZ, old_handler);

  EXPECT_EQ(read_bytes(path), before);
  EXPECT_FALSE(fs::exists(dir.file("a.vidx.tmp")));
  EXPECT_THROW(big.save(dir.file("missing/a.vidx")), IoError);
}

// The same through save(): AtomicFile's own tests cover each call in more detail.
TEST(SaveLoadErrors, AFailingSystemCallKeepsTheOldFile) {
  const TempDir dir;
  const fs::path path = dir.file("a.vidx");
  build(Metric::l2, false, {}, 5).save(path);
  const auto before = read_bytes(path);
  vindex::detail::IndexCore<vindex::DefaultGraph> index({.dims = dims, .capacity = 5});
  index.add(small_integers(1, dims, 1).row(0), 0);
  FileOps no_write = posix_ops;
  no_write.write = [](int, const void*, std::size_t) -> ssize_t {
    errno = ENOSPC;
    return -1;
  };
  FileOps no_sync = posix_ops;
  no_sync.sync = [](int) {
    errno = EIO;
    return -1;
  };
  FileOps no_rename = posix_ops;
  no_rename.rename = [](const char*, const char*) {
    errno = EACCES;
    return -1;
  };
  for (const FileOps& ops : {no_write, no_sync, no_rename}) {
    EXPECT_THROW(index.save(path, ops), IoError);
    EXPECT_EQ(read_bytes(path), before);
    EXPECT_FALSE(fs::exists(dir.file("a.vidx.tmp")));
  }
}

// An empty file has no rows whose size could look wrong, but the index would still allocate them.
TEST(SaveLoadErrors, ACapacityThatOverflowsMemoryIsAFormatError) {
  const TempDir dir;
  Index({.dims = 3, .capacity = 5}).save(dir.file("a.vidx"));
  auto bytes = read_bytes(dir.file("a.vidx"));
  put(std::span(bytes), 16, std::uint64_t{1} << 61U);  // dims
  put(std::span(bytes), 40, std::uint64_t{1} << 20U);  // capacity
  vindex::test::restamp(bytes);
  write_bytes(dir.file("a.vidx"), bytes);
  EXPECT_THROW((void)Index::load(dir.file("a.vidx")), FormatError);
}

TEST(SaveLoadErrors, MissingAndEmptyFiles) {
  const TempDir dir;
  EXPECT_THROW((void)Index::load(dir.file("missing")), IoError);
  EXPECT_THROW((void)Index::load(dir.file(".")), IoError);
  write_bytes(dir.file("empty"), {});
  EXPECT_THROW((void)Index::load(dir.file("empty")), FormatError);
}

// ---- files with correct checksums but a wrong structure ----

/// A saved index that can be changed in memory.
class Image {
 public:
  explicit Image(const fs::path& path) : bytes_(read_bytes(path)), file_(path) {}

  /// The values before any change.
  [[nodiscard]] const IndexFile& file() const { return file_; }
  [[nodiscard]] std::span<std::byte> bytes() { return bytes_; }

  template <class T>
  void set(SectionId section, std::size_t at, T value) {
    put(std::span(bytes_), file_.header().section(section).offset + at, value);
  }
  void set_parent(std::uint32_t id, std::uint32_t parent) {
    set(SectionId::parents, std::size_t{id} * 4, parent);
  }
  /// Word 0 of a list is its count, the others are its slots.
  void set_layer0(std::uint32_t id, std::size_t word, std::uint32_t value) {
    set(SectionId::layer0, (id * block0_) + (word * 4), value);
  }
  /// The first upper block belongs to the first node with a level above 0.
  void set_first_upper(std::size_t word, std::uint32_t value) {
    set(SectionId::upper, word * 4, value);
  }

  /// The first id for which `test` is true.
  template <class Test>
  [[nodiscard]] std::uint32_t find(const Test& test) const {
    for (std::uint32_t id = 0; id < file_.count(); ++id) {
      if (test(id)) {
        return id;
      }
    }
    ADD_FAILURE() << "the test index has no such node";
    return 0;
  }
  [[nodiscard]] std::vector<std::uint32_t> list(std::uint32_t id, std::size_t layer = 0) const {
    std::vector<std::uint32_t> out;
    file_.neighbors(id, layer, out);
    return out;
  }
  [[nodiscard]] std::size_t children(std::uint32_t id) const {
    std::size_t out = 0;
    for (std::uint32_t x = 0; x < file_.count(); ++x) {
      out += file_.parent(x) == id ? 1U : 0U;
    }
    return out;
  }

 private:
  std::vector<std::byte> bytes_;
  IndexFile file_;
  std::size_t block0_ = (1 + (2 * file_.header().m)) * 4;
};

struct BadFile {
  std::string name;
  bool int8 = false;
  std::function<void(Image&)> change;
  std::string message;
};

// Three tags: ("a", 1) on ids 0 and 1, ("a", 2) on id 1, ("a", "x") on id 2. In bytes: the number
// of tags at 0; key at 8, kind at 17, value at 18, number of ids at 26, ids at 34 and 38; then the
// same for the second tag from 42, with its id at 68; and for the third from 72, where the value is
// a length at 82 and a byte at 90, and its id at 99.
struct BadTags {
  std::string name;
  std::function<void(Image&)> change;
  std::string message;
};

class BadTagsFile : public testing::TestWithParam<BadTags> {};

TEST_P(BadTagsFile, IsRejected) {
  const TempDir dir;
  Index index({.dims = 2, .capacity = 100});
  using vindex::Tag;
  const std::vector<std::vector<Tag>> tags{
      {{"a", std::uint64_t{1}}}, {{"a", std::uint64_t{1}}, {"a", std::uint64_t{2}}}, {{"a", "x"}}};
  index.add_batch(small_integers(3, 2, 1), tags);
  index.save(dir.file("good.vidx"));
  Image image(dir.file("good.vidx"));
  ASSERT_EQ(image.file().header().section(SectionId::tags).length, 103U);
  GetParam().change(image);
  vindex::test::restamp(image.bytes());
  write_bytes(dir.file("bad.vidx"), image.bytes());
  for (const auto open : {&Index::load, &Index::open_mmap}) {
    try {
      (void)open(dir.file("bad.vidx"));
      ADD_FAILURE() << "loaded";
    } catch (const FormatError& e) {
      const std::string error = e.what();
      EXPECT_NE(error.find("section 'tags': "), std::string::npos) << error;
      EXPECT_NE(error.find(GetParam().message), std::string::npos) << error;
    }
  }
}

template <class T>
std::function<void(Image&)> set_tags(std::size_t at, T value) {
  return [=](Image& i) { i.set(SectionId::tags, at, value); };
}

constexpr std::uint64_t huge = ~std::uint64_t{0};
INSTANTIATE_TEST_SUITE_P(
    All, BadTagsFile,
    testing::Values(
        BadTags{"MoreTagsThanThereAre", set_tags(0, std::uint64_t{4}), "middle of a tag"},
        BadTags{"HugeCount", set_tags(0, huge), "middle of a tag"},
        BadTags{"BytesLeft", set_tags(0, std::uint64_t{2}), "31 bytes after the last tag"},
        BadTags{"KeyTooLong", set_tags(8, huge), "middle of a tag"},
        BadTags{"UnknownKind", set_tags(17, std::uint8_t{2}), "unknown kind 2"},
        BadTags{"TextTooLong", set_tags(82, std::uint64_t{14}), "middle of a tag"},
        BadTags{"NoIds", set_tags(26, std::uint64_t{0}), "tag 0 has no vectors"},
        BadTags{"TooManyIds", set_tags(91, std::uint64_t{2}), "middle of a tag"},
        BadTags{"HugeNumberOfIds", set_tags(26, huge), "middle of a tag"},
        BadTags{"RepeatedTag", set_tags(52, std::uint64_t{1}), "tag 1 is repeated"},
        BadTags{"ValuesOutOfOrder", set_tags(18, std::uint64_t{3}), "tag 1 is repeated or out"},
        BadTags{"KeysOutOfOrder", set_tags(16, 'b'), "tag 1 is repeated or out"},
        BadTags{"RepeatedId", set_tags(38, std::uint32_t{0}), "ids of tag 0 are not in order"},
        BadTags{"IdsOutOfOrder", set_tags(34, std::uint32_t{2}), "ids of tag 0 are not in order"},
        BadTags{"IdPastTheEnd", set_tags(99, std::uint32_t{3}), "id 3, which is not a node"}),
    [](const auto& param) { return param.param.name; });

class BadStructure : public testing::TestWithParam<BadFile> {};

TEST_P(BadStructure, IsRejected) {
  const TempDir dir;
  build(Metric::l2, GetParam().int8, dir.file("scratch")).save(dir.file("good.vidx"));
  Image image(dir.file("good.vidx"));
  GetParam().change(image);
  vindex::test::restamp(image.bytes());
  const fs::path bad = dir.file("bad.vidx");
  write_bytes(bad, image.bytes());
  try {
    (void)Index::load(bad);
    ADD_FAILURE() << "loaded";
  } catch (const FormatError& e) {
    const std::string error = e.what();
    EXPECT_TRUE(error.starts_with(bad.string() + ": ")) << error;
    EXPECT_NE(error.find(GetParam().message), std::string::npos) << error;
  }
}

constexpr std::size_t max_links = 8;  // M = 4

std::uint32_t root_of(const Image& i) {
  return i.find([&](std::uint32_t id) { return i.file().parent(id) == no_id; });
}

/// A node other than the root that could take one more child.
std::uint32_t spare(const Image& i) {
  return i.find([&](std::uint32_t id) { return id != root_of(i) && i.children(id) < 4; });
}

/// A layer-0 node without children.
std::uint32_t childless(const Image& i) {
  return i.find([&](std::uint32_t id) {
    return i.file().level(id) == 0 && i.children(id) == 0 && id != root_of(i);
  });
}

bool links(const Image& i, std::uint32_t from, std::uint32_t to) {
  const auto list = i.list(from);
  return std::ranges::find(list, to) != list.end();
}

/// A node whose layer-0 list has no unused slot.
std::uint32_t full_node(const Image& i) {
  return i.find([&](std::uint32_t id) { return i.list(id).size() == max_links; });
}

/// Gives a childless node a new parent that is linked with it in one direction only.
void one_way_parent(Image& i, bool up) {
  for (std::uint32_t id = 0; id < i.file().count(); ++id) {
    if (i.children(id) != 0 || id == root_of(i)) {
      continue;
    }
    for (std::uint32_t p = 0; p < i.file().count(); ++p) {
      if (p != id && i.children(p) < 4 && links(i, id, p) == up && links(i, p, id) != up) {
        i.set_parent(id, p);
        return;
      }
    }
  }
  ADD_FAILURE() << "the test index has no one-way link";
}

INSTANTIATE_TEST_SUITE_P(
    All, BadStructure,
    testing::Values(
        // Levels and entry point.
        BadFile{"LevelTooHigh", false,
                [](Image& i) {
                  i.set(SectionId::levels, 0, static_cast<std::uint8_t>(i.file().level(0) + 1));
                },
                "upper-layer blocks"},
        BadFile{"EntryPointNotOnTop", false,
                [](Image& i) {
                  put(i.bytes(), 72,
                      i.find([&](std::uint32_t id) { return i.file().level(id) == 0; }));
                },
                "entry point"},
        // Tree.
        BadFile{"ParentOutOfRange", false, [](Image& i) { i.set_parent(9, n); }, "not a node"},
        BadFile{"TwoRoots", false, [](Image& i) { i.set_parent(root_of(i) == 9 ? 10 : 9, no_id); },
                "no parent"},
        BadFile{"NoRoot", false, [](Image& i) { i.set_parent(root_of(i), spare(i)); }, "ancestor"},
        BadFile{"OwnParent", false, [](Image& i) { i.set_parent(spare(i), spare(i)); }, "ancestor"},
        BadFile{"Cycle", false,
                [](Image& i) {
                  const std::uint32_t child = i.find([&](std::uint32_t id) {
                    const std::uint32_t p = i.file().parent(id);
                    return p != no_id && i.file().parent(p) != no_id && i.children(id) < 4;
                  });
                  i.set_parent(i.file().parent(child), child);
                },
                "ancestor"},
        BadFile{"TooManyChildren", false,
                [](Image& i) {
                  const std::uint32_t root = root_of(i);
                  for (std::uint32_t id = 0; id < 6; ++id) {
                    if (id != root) {
                      i.set_parent(id, root);
                    }
                  }
                },
                "more than 4 children"},
        BadFile{"ParentNotLinked", false,
                [](Image& i) {
                  const std::uint32_t leaf = i.find([&](std::uint32_t id) {
                    return i.file().parent(id) != no_id && i.children(id) == 0;
                  });
                  const auto list = i.list(leaf);
                  i.set_parent(leaf, i.find([&](std::uint32_t id) {
                    return id != leaf && i.children(id) < 4 &&
                           std::ranges::find(list, id) == list.end();
                  }));
                },
                "both ways"},
        BadFile{"ParentDoesNotLinkBack", false, [](Image& i) { one_way_parent(i, true); },
                "both ways"},
        BadFile{"NoLinkToTheParent", false, [](Image& i) { one_way_parent(i, false); },
                "both ways"},
        // Links.
        BadFile{"TooManyLinks", false, [](Image& i) { i.set_layer0(5, 0, max_links + 1); },
                "at most 8"},
        BadFile{"HugeLinkCount", false, [](Image& i) { i.set_layer0(5, 0, no_id); }, "at most 8"},
        BadFile{"UnusedSlot", false,
                [](Image& i) {
                  const std::uint32_t id =
                      i.find([&](std::uint32_t x) { return i.list(x).size() < max_links; });
                  i.set_layer0(id, max_links, 1);
                },
                "unused slot"},
        BadFile{"LinkOutOfRange", false, [](Image& i) { i.set_layer0(5, 1, n); }, "links to 300"},
        BadFile{"LinkToItself", false, [](Image& i) { i.set_layer0(5, 1, 5); }, "links to 5"},
        BadFile{"RepeatedLink", false, [](Image& i) { i.set_layer0(5, 2, i.list(5).front()); },
                "twice"},
        BadFile{"RepeatedLinkInTheFirstTwoSlots", false,
                [](Image& i) { i.set_layer0(full_node(i), 2, i.list(full_node(i)).front()); },
                "twice"},
        BadFile{"RepeatedLinkInTheLastTwoSlots", false,
                [](Image& i) {
                  const std::uint32_t id = full_node(i);
                  i.set_layer0(id, max_links, i.list(id).at(max_links - 2));
                },
                "twice"},
        BadFile{
            "RepeatedLinkInTheFirstAndLastSlot", false,
            [](Image& i) { i.set_layer0(full_node(i), max_links, i.list(full_node(i)).front()); },
            "twice"},
        BadFile{"RepeatedUpperLinkInTheLastSlots", false,
                [](Image& i) {
                  const auto list =
                      i.list(i.find([&](std::uint32_t x) { return i.file().level(x) > 0; }), 1);
                  i.set_first_upper(list.size(), list.at(list.size() - 2));
                },
                "twice"},
        BadFile{"RepeatedUpperLink", false,
                [](Image& i) {
                  const std::uint32_t id =
                      i.find([&](std::uint32_t x) { return i.file().level(x) > 0; });
                  i.set_first_upper(2, i.list(id, 1).front());
                },
                "twice"},
        BadFile{"LinkToAnUnusedId", false,
                [](Image& i) {
                  const std::uint32_t id = childless(i);
                  i.set(SectionId::labels, std::size_t{id} * 8, no_label);
                  i.set_parent(id, no_id);
                  for (std::size_t word = 0; word <= max_links; ++word) {
                    i.set_layer0(id, word, 0);
                  }
                },
                "which is not another node"},
        BadFile{"UpperLinkOutOfRange", false, [](Image& i) { i.set_first_upper(1, n); },
                "'upper layers': "},
        BadFile{"UpperLinkToALowerNode", false,
                [](Image& i) {
                  i.set_first_upper(
                      1, i.find([&](std::uint32_t id) { return i.file().level(id) == 0; }));
                },
                "on this layer"},
        // Unused ids and labels.
        BadFile{"UnusedIdWithAParent", false,
                [](Image& i) {
                  const std::uint32_t id = i.find(
                      [&](std::uint32_t x) { return i.file().level(x) == 0 && x != root_of(i); });
                  i.set(SectionId::labels, std::size_t{id} * 8, no_label);
                },
                "unused id"},
        BadFile{"UnusedIdWithLinks", false,
                [](Image& i) {
                  const std::uint32_t id = i.find([&](std::uint32_t x) {
                    return i.file().level(x) == 0 && i.children(x) == 0 && x != root_of(i);
                  });
                  i.set(SectionId::labels, std::size_t{id} * 8, no_label);
                  i.set_parent(id, no_id);
                },
                "'layer 0': "},
        BadFile{"RepeatedLabel", false,
                [](Image& i) { i.set(SectionId::labels, 8, std::uint64_t{3}); }, "'labels': "},
        // Tombstones. 300 ids: the last of 5 words has 44 bits in use.
        BadFile{"RepeatedLabelOfTwoLiveVectorsBesideARemovedOne", false,
                [](Image& i) {
                  i.set(SectionId::tombstones, 0, std::uint64_t{1});  // id 0, label 3
                  i.set(SectionId::labels, 8, std::uint64_t{3});      // fine: id 0 is removed
                  i.set(SectionId::labels, 16, std::uint64_t{3});
                },
                "label 3 is used twice"},
        BadFile{"TombstonePastTheEnd", false,
                [](Image& i) { i.set(SectionId::tombstones, 32, std::uint64_t{1} << 44U); },
                "past the last id 299"},
        // Vectors.
        BadFile{
            "NanInARow", false,
            [](Image& i) { i.set(SectionId::vectors, 4, std::numeric_limits<float>::quiet_NaN()); },
            "not finite"},
        BadFile{"RowTooLarge", false,
                [](Image& i) { i.set(SectionId::vectors, 4, std::numeric_limits<float>::max()); },
                "too large"},
        BadFile{
            "NanInARowInt8", true,
            [](Image& i) { i.set(SectionId::vectors, 4, std::numeric_limits<float>::quiet_NaN()); },
            "not finite"},
        BadFile{"CodeOutOfRange", true,
                [](Image& i) { i.set(SectionId::codes, 1, std::int8_t{-128}); }, "-128"}),
    [](const auto& param) { return param.param.name; });

/// The rules for one list, checked in the plainest way. `block` is a count, then the slots.
bool good_list(const Image& i, std::span<const std::uint32_t> block, std::uint32_t id,
               std::size_t layer) {
  const auto slots = block.subspan(1);
  if (block[0] > slots.size()) {
    return false;
  }
  const auto used = slots.first(block[0]);
  bool good = std::set<std::uint32_t>(used.begin(), used.end()).size() == used.size();
  for (const std::uint32_t to : used) {
    good = good && to < n && to != id && i.file().level(to) >= layer;
  }
  for (const std::uint32_t slot : slots.subspan(block[0])) {
    good = good && slot == 0;
  }
  return good;
}

// Damages the links at random and compares what the loader says with good_list() and the rule that
// every tree edge is linked both ways.
TEST(LinkChecks, AgreeWithAPlainCheckerOnRandomDamage) {
  const TempDir dir;
  build(Metric::l2, false, dir.file("scratch")).save(dir.file("good.vidx"));
  const Image good(dir.file("good.vidx"));
  const std::uint32_t upper_node =
      good.find([&](std::uint32_t id) { return good.file().level(id) > 0; });
  const auto words = [](Image& i, SectionId section, std::size_t first, std::size_t size) {
    std::vector<std::uint32_t> out(size);
    const std::size_t at = i.file().header().section(section).offset + (first * 4);
    for (std::size_t w = 0; w < size; ++w) {
      out[w] = get<std::uint32_t>(i.bytes(), at + (w * 4));
    }
    return out;
  };

  std::mt19937 rng(7);  // NOLINT(cert-msc32-c,cert-msc51-cpp): fixed seed on purpose
  const auto below = [&](std::size_t end) { return static_cast<std::uint32_t>(rng() % end); };
  std::size_t accepted = 0;
  std::size_t repeated = 0;
  constexpr std::size_t rounds = 300;
  for (std::size_t round = 0; round < rounds; ++round) {
    Image image(dir.file("good.vidx"));
    const bool upper = round % 4 == 0;
    const std::uint32_t id = upper ? upper_node : below(n);
    const auto list = good.list(id, upper ? 1 : 0);
    const std::array<std::uint32_t, 6> values{
        list.at(below(list.size())), below(n), below(n), below(n + 3), id, 0};
    const std::uint32_t value = values.at(below(values.size()));
    const std::size_t word = below((upper ? max_links / 2 : max_links) + 1);
    if (upper) {
      image.set_first_upper(word, value);
    } else {
      image.set_layer0(id, word, value);
    }

    std::vector<std::vector<std::uint32_t>> layer0;
    layer0.reserve(n);
    for (std::uint32_t x = 0; x < n; ++x) {
      layer0.push_back(words(image, SectionId::layer0, x * (1 + max_links), 1 + max_links));
    }
    bool expected =
        good_list(good, words(image, SectionId::upper, 0, 1 + (max_links / 2)), upper_node, 1);
    for (std::uint32_t x = 0; x < n; ++x) {
      expected = expected && good_list(good, layer0[x], x, 0);
    }
    const auto links = [&](std::uint32_t from, std::uint32_t to) {
      const auto used = std::span(layer0[from]).subspan(1).first(layer0[from][0]);
      return std::ranges::find(used, to) != used.end();
    };
    for (std::uint32_t x = 0; expected && x < n; ++x) {
      const std::uint32_t p = good.file().parent(x);
      expected = p == no_id || (links(x, p) && links(p, x));
    }

    vindex::test::restamp(image.bytes());
    write_bytes(dir.file("changed.vidx"), image.bytes());
    for (const auto open : {&Index::load, &Index::open_mmap}) {
      std::string error;
      try {
        (void)open(dir.file("changed.vidx"));
      } catch (const FormatError& e) {
        error = e.what();
      }
      ASSERT_EQ(error.empty(), expected)
          << "round " << round << ": node " << id << (upper ? " layer 1" : " layer 0") << " word "
          << word << " = " << value << ": " << error;
      repeated += error.find("twice") != std::string::npos ? 1U : 0U;
    }
    accepted += expected ? 1U : 0U;
  }
  // Otherwise the comparison shows little.
  EXPECT_GT(accepted, rounds / 20);
  EXPECT_GT(repeated, rounds / 20);
}

}  // namespace
