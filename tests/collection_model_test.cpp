// Random writes, snapshots, compactions, damage and reopening, against a map and brute force
// (ADR 0015).
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "collection.hpp"
#include "distance/distance.hpp"
#include "errors.hpp"
#include "index_files.hpp"
#include "temp_dir.hpp"
#include "vindex/filter.hpp"
#include "vindex/index.hpp"
#include "vindex/metric.hpp"
#include "wal.hpp"
#include "wal_format.hpp"

namespace {

using vindex::Metric;
using vindex::server::Collection;
using vindex::server::CollectionFull;
using vindex::server::CollectionOptions;
using vindex::server::Durability;
using vindex::server::Point;
using vindex::server::Remove;
using vindex::server::Unavailable;
using vindex::server::Upsert;
using vindex::test::TempDir;

constexpr std::size_t dims = 3;
constexpr std::size_t capacity = 40;
using Model = std::map<std::uint64_t, Point>;

/// Repeats `write` while the collection is being compacted. False if the collection is full.
template <class Write>
bool accepted(const Write& write) {
  while (true) {
    try {
      write();
      return true;
    } catch (const Unavailable&) {
      std::this_thread::yield();
    } catch (const CollectionFull&) {
      return false;
    }
  }
}

/// (distance, id) of all points with the tag, or of all points.
std::vector<std::pair<float, std::uint64_t>> brute_force(const Model& model,
                                                         const std::vector<float>& query,
                                                         std::optional<std::uint64_t> tag) {
  std::vector<std::pair<float, std::uint64_t>> out;
  for (const auto& [id, p] : model) {
    if (!tag || p.tags.front().value == vindex::TagValue(*tag)) {  // every point has one
      out.emplace_back(vindex::distance::distance(Metric::l2, query, p.vector), id);
    }
  }
  std::ranges::sort(out);
  return out;
}

void check(const Collection& c, const Model& model, std::mt19937& rng) {
  std::vector<float> query(dims);
  for (float& x : query) {
    x = static_cast<float>(rng() % 10);
  }
  for (const std::optional<std::uint64_t> tag : {std::optional<std::uint64_t>(), {1}}) {
    vindex::Filter filter;
    if (tag) {
      filter.push_back({.key = "t", .any_of = {*tag}});
    }
    std::vector<std::pair<float, std::uint64_t>> found;
    for (const auto& n : c.search(query, capacity, capacity, filter)) {
      found.emplace_back(n.distance, n.label);
    }
    std::ranges::sort(found);
    ASSERT_EQ(found, brute_force(model, query, tag));
  }
}

class CollectionModel : public testing::TestWithParam<unsigned> {};
INSTANTIATE_TEST_SUITE_P(Seeds, CollectionModel, testing::Range(0U, 8U));

TEST_P(CollectionModel, MatchesAMap) {
  const TempDir dir;
  const std::filesystem::path path = dir.file("c");
  std::mt19937 rng(GetParam());  // NOLINT(cert-msc32-c,cert-msc51-cpp): fixed seed on purpose
  std::map<std::string, int> events;
  CollectionOptions options;
  options.mode = GetParam() % 2 == 0 ? Durability::durable : Durability::fast;
  options.snapshot_points = 30;
  options.compact_ratio = GetParam() % 3 == 0 ? 2.0 : 0.3;  // 2: only when an upsert needs it
  options.log = [&](std::string_view line) {
    for (const char* event : {"damaged snapshot", "compaction: done", "snapshot "}) {
      events[event] += line.find(event) != std::string_view::npos ? 1 : 0;
    }
  };
  Model model;
  (void)Collection::create(
      path, {.dims = dims, .m = 4, .ef_construction = 20, .capacity = capacity}, options);
  int full = 0;
  int step = 0;
  // Uses the collection until it is time to open it again.
  const auto session = [&](Collection& c) {
    for (; step < 400; ++step) {
      const auto action = rng() % 100;
      if (action >= 94) {
        ++step;
        return;
      }
      if (action < 65) {
        Upsert points(1 + (rng() % 6));
        for (Point& p : points) {
          p.id = rng() % 45;  // more than fit
          for (std::size_t d = 0; d < dims; ++d) {
            p.vector.push_back(static_cast<float>(rng() % 10));
          }
          p.tags = {{.key = "t", .value = std::uint64_t{rng() % 3}}};
        }
        const bool ok = accepted([&] { c.upsert(points); });
        ASSERT_EQ(ok, model.size() + points.size() <= capacity) << "step " << step;
        full += ok ? 0 : 1;
        for (const Point& p : points) {
          if (ok) {
            model.insert_or_assign(p.id, p);
          }
        }
      } else if (action < 90) {
        Remove ids(1 + (rng() % 6));
        for (std::uint64_t& id : ids) {
          id = rng() % 45;
          model.erase(id);
        }
        ASSERT_TRUE(accepted([&] { c.remove(ids); }));
      } else {
        c.snapshot();
      }
      ASSERT_NO_FATAL_FAILURE(check(c, model, rng)) << "step " << step;
    }
  };
  while (step < 400) {
    const auto files = vindex::server::list_files(path);
    if (files.snapshots.size() > 1 && rng() % 2 == 0) {
      const auto newest = path / vindex::server::snapshot_name(files.snapshots.back());
      auto bytes = vindex::test::read_bytes(newest);
      bytes[rng() % bytes.size()] ^= std::byte{1};
      vindex::test::write_bytes(newest, bytes);
    }
    Collection c = Collection::open(path, options);
    ASSERT_NO_FATAL_FAILURE(check(c, model, rng)) << "opened at step " << step;
    ASSERT_NO_FATAL_FAILURE(session(c));
  }
  EXPECT_GT(full, 0);
  for (const char* event : {"damaged snapshot", "compaction: done", "snapshot "}) {
    EXPECT_GT(events[event], 0) << event;
  }
}

}  // namespace
