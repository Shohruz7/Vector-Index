// Tagged vectors and filtered searches (ADR 0006).
#include "vindex/filter.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "filter/planner.hpp"
#include "index_core.hpp"
#include "index_files.hpp"
#include "persist/index_file.hpp"
#include "temp_dir.hpp"
#include "vindex/error.hpp"
#include "vindex/index.hpp"

namespace {

using vindex::Filter;
using vindex::Index;
using vindex::IndexParams;
using vindex::InvalidArgument;
using vindex::Matrix;
using vindex::Metric;
using vindex::Neighbor;
using vindex::Tag;
using vindex::filter::Strategy;
using vindex::test::read_bytes;
using vindex::test::same;
using vindex::test::small_integers;
using vindex::test::TempDir;
using Core = vindex::detail::IndexCore<vindex::DefaultGraph>;

constexpr std::size_t n = 200;
constexpr std::size_t dims = 6;

IndexParams params(Metric metric = Metric::l2) {
  return {.dims = dims, .metric = metric, .m = 3, .ef_construction = 20, .capacity = n + 10};
}

// Label 1000 + i. "third": i % 3; "half": "even" or "odd"; "rare": only on 7 and 8.
std::vector<Tag> tags_of(std::size_t i) {
  std::vector<Tag> tags{{.key = "third", .value = i % 3},
                        {.key = "half", .value = i % 2 == 0 ? "even" : "odd"}};
  if (i == 7 || i == 8) {
    tags.push_back({.key = "rare", .value = "yes"});
  }
  return tags;
}

struct Case {
  Filter filter;
  bool (*matches)(std::size_t i);
};

std::vector<Case> cases() {
  const auto number = [](std::uint64_t v) { return vindex::TagValue(v); };
  return {
      {.filter = {}, .matches = [](std::size_t) { return true; }},
      {.filter = {{"third", {number(1)}}}, .matches = [](std::size_t i) { return i % 3 == 1; }},
      {.filter = {{"third", {number(0), number(2)}}, {"half", {"odd"}}},
       .matches = [](std::size_t i) { return i % 3 != 1 && i % 2 == 1; }},
      {.filter = {{"rare", {"yes"}}}, .matches = [](std::size_t i) { return i == 7 || i == 8; }},
      {.filter = {{"rare", {"yes"}}, {"half", {"odd"}}},
       .matches = [](std::size_t i) { return i == 7; }},
      {.filter = {{"rare", {"no"}}}, .matches = [](std::size_t) { return false; }},
      {.filter = {{"unknown", {"yes"}}}, .matches = [](std::size_t) { return false; }},
      {.filter = {{"half", {}}}, .matches = [](std::size_t) { return false; }},
  };
}

bool removed(std::size_t i) { return i % 5 == 2; }

class FilterModes : public testing::TestWithParam<std::tuple<Metric, std::string>> {};
INSTANTIATE_TEST_SUITE_P(
    All, FilterModes,
    testing::Combine(testing::Values(Metric::l2, Metric::inner_product, Metric::cosine),
                     testing::Values("f32", "mapped", "int8", "int8_mapped", "loaded", "compacted",
                                     "compacted_parallel")),
    [](const auto& param) {
      return std::string(to_string(std::get<0>(param.param))) + "_" + std::get<1>(param.param);
    });

TEST_P(FilterModes, EveryStrategyFindsTheNearestMatches) {
  const auto& [metric, mode] = GetParam();
  const TempDir dir;
  const Matrix<float> data = small_integers(n, dims, 1);
  auto core = std::make_unique<Core>(params(metric));
  for (std::size_t i = 0; i < n; ++i) {
    core->add(data.row(i), 1000 + i, tags_of(i));
  }
  for (std::size_t i = 0; i < n; ++i) {
    ASSERT_EQ(removed(i) && core->remove(1000 + i), removed(i));
  }
  const bool int8 = mode.starts_with("int8");
  if (int8) {
    core->quantize(dir.file("scratch"));
  }
  if (mode.starts_with("compacted")) {
    auto fresh = std::make_unique<Core>(params(metric));
    core->copy_live_to(*fresh, mode == "compacted" ? 1 : 4);
    core = std::move(fresh);
  }
  if (mode.ends_with("mapped") || mode == "loaded") {
    core->save(dir.file("a.vidx"));
    core = std::make_unique<Core>(vindex::persist::IndexFile(
        dir.file("a.vidx"),
        mode == "loaded" ? vindex::persist::RowCheck::full : vindex::persist::RowCheck::skip));
  }
  const Matrix<float> queries = small_integers(10, dims, 2);
  for (const Case& c : cases()) {
    for (std::size_t q = 0; q < queries.rows(); ++q) {
      const auto query = queries.row(q);
      // Everything, exactly; ties may come in another order in a parallel rebuild.
      std::vector<Neighbor> want = core->search(query, n, n, int8 ? n : 0);
      std::erase_if(want, [&](const Neighbor& f) noexcept { return !c.matches(f.label - 1000); });
      for (const auto strategy : {Strategy::scan, Strategy::traverse, Strategy::automatic}) {
        ASSERT_TRUE(
            same(core->search_filtered(query, n, n, c.filter, int8 ? n : 0, strategy), want));
      }
      ASSERT_TRUE(std::ranges::none_of(
          want, [](const Neighbor& f) noexcept { return removed(f.label - 1000); }));
      // A scan is exact at any ef, and every strategy is complete at any ef.
      std::vector<Neighbor> best = want;
      best.resize(std::min<std::size_t>(best.size(), 10));
      ASSERT_TRUE(
          same(core->search_filtered(query, 10, 1, c.filter, int8 ? n : 0, Strategy::scan), best));
      for (const auto strategy : {Strategy::scan, Strategy::traverse, Strategy::automatic}) {
        const auto found = core->search_filtered(query, 10, 1, c.filter, 0, strategy);
        ASSERT_EQ(found.size(), best.size());
        ASSERT_TRUE(std::ranges::all_of(found, [&](const Neighbor& f) noexcept {
          return c.matches(f.label - 1000) && !removed(f.label - 1000);
        }));
        ASSERT_TRUE(
            same(core->search_filtered_with_stats(query, 10, 1, c.filter, 0, strategy).neighbors,
                 found));
      }
    }
  }
}

// Points on a line. The matches are the upper 40%: many enough to try the graph first.
TEST(FilteredSearch, FallsBackToAScanWhenTheMatchesAreFarAway) {
  constexpr std::size_t points = 2000;
  constexpr std::size_t matches = 800;
  Core core({.dims = 1, .m = 4, .ef_construction = 40, .capacity = points});
  for (std::size_t i = 0; i < points; ++i) {
    const std::vector<Tag> far{{.key = "far", .value = "yes"}};
    core.add(std::vector<float>{static_cast<float>(i)}, i,
             i >= points - matches ? far : std::vector<Tag>{});
  }
  const Filter filter{{"far", {"yes"}}};
  ASSERT_FALSE(vindex::filter::scan_first(matches, 10, points));

  const std::vector<float> away{0.0F};
  const auto fallback = core.search_filtered_with_stats(away, 5, 10, filter);
  const auto scan = core.search_filtered_with_stats(away, 5, 10, filter, 0, Strategy::scan);
  EXPECT_TRUE(same(fallback.neighbors, scan.neighbors));
  EXPECT_EQ(fallback.neighbors.front().label, points - matches);
  EXPECT_EQ(scan.stats.distance_computations, matches);
  EXPECT_EQ(scan.stats.visited, 0U);
  EXPECT_GE(fallback.stats.distance_computations, 2 * matches);          // both parts
  EXPECT_LE(fallback.stats.distance_computations, (2 * matches) + 200);  // plus the upper layers

  const std::vector<float> near{1900.0F};
  const auto walk = core.search_filtered_with_stats(near, 5, 10, filter);
  EXPECT_LT(walk.stats.distance_computations, matches);
  EXPECT_EQ(walk.neighbors.front().label, 1900U);
}

TEST(FilteredSearch, ChecksItsArguments) {
  const Index index(params());
  const std::vector<float> query(dims, 1.0F);
  EXPECT_TRUE(index.search_filtered(query, 3, 10, {}).empty());
  EXPECT_TRUE(index.search_filtered(query, 3, 10, {{"a", {"b"}}}).empty());
  EXPECT_THROW((void)index.search_filtered(query, 0, 10, {}), InvalidArgument);
  EXPECT_THROW((void)index.search_filtered(query, 3, 10, {}, 5), InvalidArgument);  // not int8
  EXPECT_THROW((void)index.search_filtered(std::span(query).first(2), 3, 10, {}), InvalidArgument);
}

TEST(TaggedAdd, ARejectedVectorLeavesNoTags) {
  Index index(params());
  const std::vector<float> a(dims, 1.0F);
  const std::vector<Tag> red{{.key = "color", .value = "red"}};
  const std::vector<Tag> blue{{.key = "color", .value = "blue"}};
  index.add(a, 1, red);
  EXPECT_THROW(index.add(a, 1, blue), InvalidArgument);
  EXPECT_THROW(index.add(std::span(a).first(1), 2, blue), InvalidArgument);
  index.add(a, 3);  // no tags
  EXPECT_TRUE(index.search_filtered(a, 5, 10, {{"color", {"blue"}}}).empty());
  EXPECT_EQ(index.search_filtered(a, 5, 10, {{"color", {"red"}}}).size(), 1U);
  // A label that comes back has only its new tags.
  EXPECT_TRUE(index.remove(1));
  index.add(a, 1, blue);
  EXPECT_TRUE(index.search_filtered(a, 5, 10, {{"color", {"red"}}}).empty());
  EXPECT_EQ(index.search_filtered(a, 5, 10, {{"color", {"blue"}}}).size(), 1U);
}

TEST(TaggedBatch, IsTheSameAsSingleAdds) {
  const TempDir dir;
  const Matrix<float> data = small_integers(n, dims, 1);
  std::vector<std::vector<Tag>> tags;
  Index one_by_one(params());
  for (std::size_t i = 0; i < n; ++i) {
    tags.push_back(tags_of(i));
    one_by_one.add(data.row(i), i, tags.back());
  }
  Index batch(params());
  batch.add_batch(data, tags);
  batch.save(dir.file("batch"));
  one_by_one.save(dir.file("single"));
  EXPECT_EQ(read_bytes(dir.file("batch")), read_bytes(dir.file("single")));

  Index parallel(params());
  parallel.add_batch(data, tags, 4);
  for (const Case& c : cases()) {
    const auto found = parallel.search_filtered(data.row(0), n, n, c.filter);
    std::size_t want = 0;
    for (std::size_t i = 0; i < n; ++i) {
      want += c.matches(i) ? 1U : 0U;
    }
    EXPECT_EQ(found.size(), want);
    EXPECT_TRUE(
        std::ranges::all_of(found, [&](const Neighbor& f) noexcept { return c.matches(f.label); }));
  }
}

TEST(TaggedBatch, NeedsOneListPerRow) {
  Index index(params());
  const Matrix<float> data = small_integers(3, dims, 1);
  EXPECT_THROW(index.add_batch(data, std::vector<std::vector<Tag>>(2)), InvalidArgument);
  EXPECT_THROW(index.add_batch(data, std::vector<std::vector<Tag>>{}), InvalidArgument);
  EXPECT_EQ(index.size(), 0U);
  index.add_batch(data, std::vector<std::vector<Tag>>(3));
  EXPECT_EQ(index.size(), 3U);
}

}  // namespace
