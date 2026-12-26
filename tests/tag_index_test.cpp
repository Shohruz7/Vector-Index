// The tag index and the planner's rule (ADR 0006).
#include "filter/tag_index.hpp"

#include <gtest/gtest.h>
#include <rapidcheck/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numeric>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "filter/planner.hpp"
#include "vindex/filter.hpp"

namespace {

using vindex::Condition;
using vindex::Filter;
using vindex::Tag;
using vindex::TagValue;
using vindex::filter::IdSet;
using vindex::filter::scan_first;
using vindex::filter::TagIndex;

std::vector<std::uint32_t> ids_in(const std::vector<std::uint64_t>& bits) {
  std::vector<std::uint32_t> out;
  for (std::uint32_t id = 0; id < bits.size() * 64; ++id) {
    if ((bits[id / 64] >> (id % 64) & 1U) != 0) {
      out.push_back(id);
    }
  }
  return out;
}

bool has(const std::vector<Tag>& tags, const std::string& key, const TagValue& value) {
  bool found = false;
  for (const Tag& t : tags) {
    found = found || (t.key == key && t.value == value);
  }
  return found;
}

bool matches(const std::vector<Tag>& tags, const Filter& filter) {
  bool all = true;
  for (const Condition& c : filter) {
    bool any = false;
    for (const TagValue& v : c.any_of) {
      any = any || has(tags, c.key, v);
    }
    all = all && any;
  }
  return all;
}

TEST(IdSet, BecomesABitmapAboveCapacityOver32) {
  constexpr std::size_t capacity = 320;
  IdSet set;
  std::vector<std::uint32_t> added;
  for (std::uint32_t i = 0; i < 12; ++i) {
    const std::uint32_t id = (i * 77U) % 320U;  // not in order
    set.add(id, capacity);
    set.add(id, capacity);  // a repeated tag
    added.push_back(id);
    std::ranges::sort(added);
    EXPECT_EQ(set.is_bitmap(), i >= 10) << i;
    EXPECT_EQ(set.size(), i + 1U);
    EXPECT_EQ(set.sorted(), added);
  }
  set.erase(1);  // not there
  EXPECT_EQ(set.size(), 12U);
  set.erase(77);
  EXPECT_EQ(set.size(), 11U);
  std::erase(added, 77U);
  EXPECT_EQ(set.sorted(), added);
}

TEST(TagIndex, NumbersAndStringsAreDifferentValues) {
  TagIndex index(100);
  index.add(3, std::vector<Tag>{{"a", std::uint64_t{1}}});
  index.add(4, std::vector<Tag>{{"a", "1"}});
  EXPECT_EQ(ids_in(index.matching({{"a", {std::uint64_t{1}}}}, 5)),
            (std::vector<std::uint32_t>{3}));
  EXPECT_EQ(ids_in(index.matching({{"a", {"1"}}}, 5)), (std::vector<std::uint32_t>{4}));
}

TEST(TagIndex, EmptyAndUnknown) {
  TagIndex index(130);
  index.add(0, std::vector<Tag>{{"a", "x"}});
  std::vector<std::uint32_t> all(129);
  std::iota(all.begin(), all.end(), 0U);
  EXPECT_EQ(ids_in(index.matching({}, 129)), all);
  EXPECT_EQ(ids_in(index.matching({}, 128)).size(), 128U);
  EXPECT_TRUE(ids_in(index.matching({}, 0)).empty());
  EXPECT_TRUE(ids_in(index.matching({{"a", {}}}, 1)).empty());
  EXPECT_TRUE(ids_in(index.matching({{"a", {"y"}}}, 1)).empty());
  EXPECT_TRUE(ids_in(index.matching({{"b", {"x"}}}, 1)).empty());
  EXPECT_TRUE(ids_in(index.matching({{"a", {"x"}}, {"b", {"x"}}}, 1)).empty());
}

// Few keys and values, so ids share tags, and tags end up on both sides of the switch to a bitmap.
RC_GTEST_PROP(TagIndexProperty, MatchesAList, ()) {
  const auto capacity = *rc::gen::inRange<std::size_t>(1, 400);
  const auto pick_tag = [] {
    const auto value = *rc::gen::inRange<std::uint64_t>(0, 4);
    return Tag{
        .key = *rc::gen::element<std::string>("a", "b", ""),
        .value = *rc::gen::arbitrary<bool>() ? TagValue(value) : TagValue(std::string(value, 'x'))};
  };
  TagIndex index(capacity);
  std::vector<std::vector<Tag>> model;
  while (model.size() < capacity) {
    std::vector<Tag> tags;
    for (int i = *rc::gen::inRange(0, 4); i > 0; --i) {
      tags.push_back(pick_tag());
    }
    const auto id = static_cast<std::uint32_t>(model.size());
    index.add(id, tags);
    if (*rc::gen::inRange(0, 4) == 0) {
      index.undo(id, tags);
      tags.clear();
    }
    model.push_back(std::move(tags));
  }
  for (int f = 0; f < 10; ++f) {
    Filter filter;
    for (int c = *rc::gen::inRange(0, 3); c > 0; --c) {
      Condition condition{.key = pick_tag().key, .any_of = {}};
      for (int v = *rc::gen::inRange(0, 4); v > 0; --v) {
        condition.any_of.push_back(pick_tag().value);
      }
      filter.push_back(std::move(condition));
    }
    std::vector<std::uint32_t> want;
    for (std::uint32_t id = 0; id < model.size(); ++id) {
      if (matches(model[id], filter)) {
        want.push_back(id);
      }
    }
    RC_ASSERT(ids_in(index.matching(filter, model.size())) == want);
  }
  // Undone tags leave nothing behind.
  std::size_t visited = 0;
  index.for_each([&](const std::string& key, const TagValue& value, const IdSet& ids) {
    ++visited;
    std::vector<std::uint32_t> want;
    for (std::uint32_t id = 0; id < model.size(); ++id) {
      if (has(model[id], key, value)) {
        want.push_back(id);
      }
    }
    RC_ASSERT(!want.empty());
    RC_ASSERT(ids.sorted() == want);
  });
  RC_ASSERT(visited == index.size());
}

TEST(Planner, ScansWhenThereAreFewMatches) {
  // 12 * 10 * 1000 = 120000, and 346^2 = 119716.
  EXPECT_TRUE(scan_first(0, 10, 1000));
  EXPECT_TRUE(scan_first(346, 10, 1000));
  EXPECT_FALSE(scan_first(347, 10, 1000));
  EXPECT_TRUE(scan_first(347, 11, 1000));
  EXPECT_TRUE(scan_first(1000, std::numeric_limits<std::size_t>::max(), 1000));  // no overflow
}

}  // namespace
