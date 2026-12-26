// Index::remove and Index::compacted (ADR 0005).
#include <gtest/gtest.h>
#include <rapidcheck/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "distance/distance.hpp"
#include "graph/hnsw.hpp"
#include "graph_compare.hpp"
#include "graph_invariants.hpp"
#include "graph_test_access.hpp"
#include "index_files.hpp"
#include "index_internal.hpp"
#include "temp_dir.hpp"
#include "vindex/error.hpp"
#include "vindex/index.hpp"

namespace {

using vindex::Index;
using vindex::IndexInternals;
using vindex::IndexParams;
using vindex::InvalidArgument;
using vindex::Matrix;
using vindex::Metric;
using vindex::Neighbor;
using vindex::no_label;
using vindex::test::check_invariants;
using vindex::test::index_diff;
using vindex::test::same;
using vindex::test::small_integers;
using vindex::test::TempDir;

constexpr std::size_t n = 200;
constexpr std::size_t dims = 6;

IndexParams params(Metric metric = Metric::l2, std::size_t capacity = n) {
  return {.dims = dims, .metric = metric, .m = 3, .ef_construction = 20, .capacity = capacity};
}

/// Row i of small_integers(n, dims, 1) under label 1000 + i.
Index build(Metric metric = Metric::l2) {
  Index index(params(metric));
  const Matrix<float> data = small_integers(n, dims, 1);
  for (std::size_t i = 0; i < n; ++i) {
    index.add(data.row(i), 1000 + i);
  }
  return index;
}

std::vector<std::uint64_t> labels_of(const std::vector<Neighbor>& found) {
  std::vector<std::uint64_t> out;
  out.reserve(found.size());
  for (const Neighbor& f : found) {
    out.push_back(f.label);
  }
  return out;
}

// ---- the traversal ----

// A path 0 - 1 - 2 - 3 of points on a line.
TEST(AcceptPolicy, RejectedNodesAreCrossedButNotReturned) {
  using vindex::graph::Candidate;
  vindex::DefaultGraph g({.capacity = 4, .m = 2, .m0 = 4});
  vindex::graph::GraphTestAccess::hand_build(g,
                                             {{.level = 0, .lists = {{1}}},
                                              {.level = 0, .lists = {{0, 2}}},
                                              {.level = 0, .lists = {{1, 3}}},
                                              {.level = 0, .lists = {{2}}}},
                                             0);
  Matrix<float> v(4, 1);
  for (std::size_t i = 0; i < 4; ++i) {
    v.row(i)[0] = static_cast<float>(i);
  }
  const std::vector<float> q{0.0F};
  vindex::graph::SearchCounters all;
  vindex::graph::SearchCounters some;
  const auto only_last = [](std::uint32_t id) noexcept { return id == 3; };
  EXPECT_EQ(g.search(q, 1, 1, v, all).front(), (Candidate{0.0F, 0}));
  // ef = 1, and everything on the way is closer than the only node that may be returned.
  EXPECT_EQ(g.search(q, 1, 1, v, some, only_last), (std::vector<Candidate>{{9.0F, 3}}));
  EXPECT_GT(some.distance_computations, all.distance_computations);
  EXPECT_TRUE(g.search(q, 4, 4, v, some, [](std::uint32_t) noexcept { return false; }).empty());
}

// ---- remove ----

/// Which labels RemovedVectorsAreNeverReturned leaves in the index.
bool keep(std::uint64_t label) { return label % 3 != 0; }

class RemoveModes : public testing::TestWithParam<std::tuple<Metric, std::string>> {};
INSTANTIATE_TEST_SUITE_P(
    All, RemoveModes,
    testing::Combine(testing::Values(Metric::l2, Metric::inner_product, Metric::cosine),
                     testing::Values("f32", "mapped", "int8", "int8_mapped", "loaded")),
    [](const auto& param) {
      return std::string(to_string(std::get<0>(param.param))) + "_" + std::get<1>(param.param);
    });

TEST_P(RemoveModes, RemovedVectorsAreNeverReturned) {
  const auto& [metric, mode] = GetParam();
  const TempDir dir;
  const Matrix<float> queries = small_integers(20, dims, 2);
  Index index = build(metric);
  const Index before = build(metric);
  std::size_t removed = 0;
  for (std::uint64_t label = 1000; label < 1000 + n; ++label) {
    if (!keep(label)) {
      ASSERT_TRUE(index.remove(label));
      ++removed;
    }
  }
  const bool int8 = mode.starts_with("int8");
  if (int8) {
    index.quantize(dir.file("scratch"));
  }
  if (mode != "f32" && mode != "int8") {
    index.save(dir.file("a.vidx"));
    index =
        mode == "loaded" ? Index::load(dir.file("a.vidx")) : Index::open_mmap(dir.file("a.vidx"));
  }
  EXPECT_EQ(index.size(), n - removed);
  EXPECT_EQ(index.removed(), removed);
  EXPECT_EQ(index.stats().size, n - removed);
  EXPECT_EQ(check_invariants(IndexInternals::graph(index)), "");

  for (std::size_t q = 0; q < queries.rows(); ++q) {
    // Exhaustive: exactly the results from before, without the removed ones.
    auto expected = before.search(queries.row(q), n, n);
    std::erase_if(expected, [&](const Neighbor& f) { return !keep(f.label); });
    ASSERT_TRUE(same(index.search(queries.row(q), n, n, int8 ? n : 0), expected)) << "query " << q;
    const std::vector<std::size_t> depths =
        int8 ? std::vector<std::size_t>{0, 30} : std::vector<std::size_t>{0};
    for (const std::size_t rerank_k : depths) {
      for (const std::size_t ef : {std::size_t{1}, std::size_t{30}}) {
        const auto found = index.search(queries.row(q), 10, ef, rerank_k);
        ASSERT_EQ(found.size(), 10U);
        ASSERT_TRUE(std::ranges::all_of(labels_of(found), keep));
        ASSERT_TRUE(
            same(index.search_with_stats(queries.row(q), 10, ef, rerank_k).neighbors, found));
      }
    }
  }
}

TEST(Remove, UnknownLabelsChangeNothing) {
  Index index = build();
  EXPECT_FALSE(index.remove(5));
  EXPECT_FALSE(index.remove(no_label));
  EXPECT_TRUE(index.remove(1005));
  EXPECT_FALSE(index.remove(1005));
  EXPECT_EQ(index.size(), n - 1);
  EXPECT_EQ(index.removed(), 1U);
  Index empty(params());
  EXPECT_FALSE(empty.remove(0));
}

TEST(Remove, ALabelCanBeUsedAgainForAnotherVector) {
  Index index(params(Metric::l2, 4));
  const std::vector<float> a(dims, 1.0F);
  const std::vector<float> b(dims, 5.0F);
  index.add(a, 7);
  EXPECT_THROW(index.add(b, 7), InvalidArgument);
  EXPECT_TRUE(index.remove(7));
  index.add(b, 7);
  const auto found = index.search(a, 5, 10);
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].label, 7U);
  EXPECT_EQ(found[0].distance, 16.0F * dims);
  EXPECT_THROW(index.add(a, 7), InvalidArgument);
}

TEST(Remove, EverythingAndThenAddAgain) {
  Index index = build();
  for (std::uint64_t label = 1000; label < 1000 + n; ++label) {
    ASSERT_TRUE(index.remove(label));
  }
  const Matrix<float> data = small_integers(1, dims, 9);
  EXPECT_EQ(index.size(), 0U);
  EXPECT_TRUE(index.search(data.row(0), 5, 50).empty());
  EXPECT_THROW(index.add(data.row(0), 1), InvalidArgument);  // every slot is still used
  EXPECT_EQ(index.compacted().size(), 0U);

  Index roomy(params(Metric::l2, 3));
  roomy.add(data.row(0), 1);
  EXPECT_TRUE(roomy.remove(1));
  roomy.add(data.row(0), 2);  // not the graph's first node, though size() is 0
  EXPECT_EQ(labels_of(roomy.search(data.row(0), 5, 5)), (std::vector<std::uint64_t>{2}));
  EXPECT_EQ(check_invariants(IndexInternals::graph(roomy)), "");
}

TEST(Remove, BatchLabelsStillContinueAfterTheLastOne) {
  Index index(params());
  index.add_batch(small_integers(10, dims, 1));
  EXPECT_TRUE(index.remove(3));
  index.add_batch(small_integers(5, dims, 2));  // 10 to 14, not 9 to 13
  EXPECT_EQ(index.size(), 14U);
  EXPECT_TRUE(index.remove(14));
  EXPECT_FALSE(index.remove(15));

  // After compaction, 13 is where labels start and is in use: nothing is added.
  Index small = index.compacted();
  EXPECT_EQ(small.size(), 13U);
  EXPECT_EQ(small.removed(), 0U);
  EXPECT_THROW(small.add_batch(small_integers(2, dims, 3)), InvalidArgument);
  EXPECT_EQ(small.size(), 13U);
}

TEST(Remove, ReadOnlyIndexesRefuse) {
  const TempDir dir;
  Index index = build();
  index.save(dir.file("a.vidx"));
  Index mapped = Index::open_mmap(dir.file("a.vidx"));
  index.quantize(dir.file("scratch"));
  for (Index* read_only : {&mapped, &index}) {
    EXPECT_THROW(read_only->remove(1000), InvalidArgument);
    EXPECT_THROW((void)read_only->compacted(), InvalidArgument);
    EXPECT_EQ(read_only->size(), n);
  }
}

// Without re-ranking, so the codes alone must tell the vectors apart.
TEST(Remove, ARemovedOutlierDoesntSpoilTheCodes) {
  const TempDir dir;
  Index index(params(Metric::l2, n + 1));
  const Matrix<float> data = small_integers(n, dims, 1);
  index.add(std::vector<float>(dims, 1e6F), 0);
  for (std::size_t i = 0; i < n; ++i) {
    index.add(data.row(i), 1000 + i);
  }
  EXPECT_TRUE(index.remove(0));
  index.quantize(dir.file("scratch"));
  for (std::size_t i = 0; i < n; ++i) {
    const auto found = index.search(data.row(i), 1, n);
    ASSERT_EQ(found.size(), 1U);
    EXPECT_TRUE(std::ranges::equal(data.row(found[0].label - 1000), data.row(i))) << "row " << i;
  }
}

// ---- compacted ----

class Compacted : public testing::TestWithParam<Metric> {};
INSTANTIATE_TEST_SUITE_P(Metrics, Compacted,
                         testing::Values(Metric::l2, Metric::inner_product, Metric::cosine),
                         [](const auto& param) { return std::string(to_string(param.param)); });

TEST_P(Compacted, IsTheIndexBuiltFromTheLiveVectorsAlone) {
  const Matrix<float> data = small_integers(n, dims, 1);
  const Matrix<float> queries = small_integers(20, dims, 2);
  Index index = build(GetParam());
  Index fresh(params(GetParam()));
  for (std::size_t i = 0; i < n; ++i) {
    if (i % 4 == 1 || i == 0) {  // 0 is the root of the spanning tree
      index.remove(1000 + i);
    } else {
      fresh.add(data.row(i), 1000 + i);
    }
  }
  const auto before = index.search(queries.row(0), 10, 30);
  Index compact = index.compacted();
  EXPECT_EQ(index_diff(fresh, compact, queries), "");
  EXPECT_EQ(vindex::test::graph_diff(IndexInternals::graph(fresh), IndexInternals::graph(compact),
                                     IndexInternals::vectors(fresh), {}),
            "");
  EXPECT_TRUE(std::ranges::equal(IndexInternals::vectors(fresh).data(),
                                 IndexInternals::vectors(compact).data()));
  EXPECT_TRUE(same(index.search(queries.row(0), 10, 30), before));
  EXPECT_EQ(index.removed(), n - fresh.size());

  // The freed slots can be used, and both indexes stay independent.
  compact.add(data.row(0), 1000);
  EXPECT_FALSE(index.remove(1000));

  const Index parallel = index.compacted(4);
  EXPECT_EQ(parallel.size(), fresh.size());
  EXPECT_EQ(check_invariants(IndexInternals::graph(parallel), true), "");
  EXPECT_TRUE(std::ranges::is_permutation(labels_of(parallel.search(queries.row(0), n, n)),
                                          labels_of(fresh.search(queries.row(0), n, n))));
}

TEST(CompactedErrors, ZeroThreads) { EXPECT_THROW((void)build().compacted(0), InvalidArgument); }

// ---- any sequence, against a list and brute force ----

struct Model {
  Metric metric = Metric::l2;
  std::vector<std::pair<std::uint64_t, std::vector<float>>> live;  // in insertion order

  [[nodiscard]] std::vector<Neighbor> search(std::span<const float> query) const {
    std::vector<std::tuple<float, std::size_t, std::uint64_t>> all;
    std::vector<float> q(query.begin(), query.end());
    normalize(q);
    for (std::size_t i = 0; i < live.size(); ++i) {
      std::vector<float> v = live[i].second;
      normalize(v);
      all.emplace_back(
          vindex::distance::distance(metric, std::span<const float>(q), std::span<const float>(v)),
          i, live[i].first);
    }
    std::ranges::sort(all);
    std::vector<Neighbor> out;
    out.reserve(all.size());
    for (const auto& [d, order, label] : all) {
      out.push_back({.label = label, .distance = d});
    }
    return out;
  }
  void normalize(std::vector<float>& v) const {
    if (metric == Metric::cosine) {
      vindex::distance::normalize(v);
    }
  }
};

RC_GTEST_PROP(RemoveProperty, AnySequenceMatchesTheModel, ()) {
  constexpr std::size_t capacity = 60;
  constexpr std::size_t d = 4;
  const auto metric = *rc::gen::element(Metric::l2, Metric::inner_product, Metric::cosine);
  Index index({.dims = d,
               .metric = metric,
               .m = *rc::gen::inRange<std::size_t>(2, 6),
               .ef_construction = *rc::gen::inRange<std::size_t>(1, 30),
               .capacity = capacity,
               .seed = *rc::gen::arbitrary<std::uint64_t>()});
  Model model{.metric = metric, .live = {}};
  std::size_t used = 0;
  const TempDir dir;
  const auto ops = *rc::gen::inRange<std::size_t>(1, 120);
  const Matrix<float> rows = small_integers(ops, d, *rc::gen::arbitrary<unsigned>(), 2);
  for (std::size_t op = 0; op < ops; ++op) {
    const std::span<const float> row = rows.row(op);
    const auto label = *rc::gen::inRange<std::uint64_t>(0, 25);  // few, so they come back often
    const auto found =
        std::ranges::find(model.live, label, &std::pair<std::uint64_t, std::vector<float>>::first);
    const int kind = *rc::gen::inRange(0, 20);
    if (kind < 11) {
      if (found != model.live.end() || used == capacity) {
        RC_ASSERT_THROWS_AS(index.add(row, label), InvalidArgument);
      } else {
        index.add(row, label);
        model.live.emplace_back(label, std::vector<float>(row.begin(), row.end()));
        ++used;
      }
    } else if (kind < 18) {
      const bool present = found != model.live.end();
      RC_ASSERT(index.remove(label) == present);
      if (found != model.live.end()) {
        model.live.erase(found);
      }
    } else if (kind == 18) {
      index.save(dir.file("a.vidx"));
      index = Index::load(dir.file("a.vidx"));
    } else {
      index = index.compacted();
      used = model.live.size();
    }
    RC_ASSERT(index.size() == model.live.size());
    RC_ASSERT(index.removed() == used - model.live.size());
    RC_ASSERT(check_invariants(IndexInternals::graph(index)).empty());
    RC_ASSERT(same(index.search(row, capacity, capacity), model.search(row)));
  }
}

}  // namespace
