// Concurrent use of one Index (ADR 0003). Most of the value is in `make test-tsan`.

#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <functional>
#include <iostream>
#include <latch>
#include <new>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "distance/distance.hpp"
#include "filter/planner.hpp"
#include "graph_invariants.hpp"
#include "index_core.hpp"
#include "index_internal.hpp"
#include "scratch_pool.hpp"
#include "vindex/error.hpp"
#include "vindex/filter.hpp"
#include "vindex/index.hpp"
#include "vindex/matrix.hpp"
#include "vindex/metric.hpp"

namespace {

using vindex::Index;
using vindex::Matrix;
using vindex::Metric;
using vindex::Neighbor;
using vindex::ScratchPool;
using vindex::Tag;

Matrix<float> random_matrix(std::size_t rows, std::size_t dims, std::uint32_t seed) {
  std::mt19937 rng(seed);
  std::normal_distribution<float> normal;
  Matrix<float> m(rows, dims);
  for (std::size_t i = 0; i < rows; ++i) {
    for (float& x : m.row(i)) {
      x = normal(rng);
    }
  }
  return m;
}

bool same(const std::vector<Neighbor>& a, const std::vector<Neighbor>& b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (a[i].label != b[i].label || a[i].distance != b[i].distance) {
      return false;
    }
  }
  return true;
}

TEST(ScratchPool, ReusesReturnedObjectsAndNeverSharesOne) {
  const ScratchPool<std::vector<float>> pool(3);
  const std::vector<float>* first = nullptr;
  {
    const auto a = pool.borrow();
    const auto b = pool.borrow();
    EXPECT_EQ(a->size(), 3U);
    EXPECT_NE(a.get(), b.get());
    first = a.get();  // destroyed last, so it is the next one handed out
  }
  const auto c = pool.borrow();
  EXPECT_EQ(c.get(), first);
}

class ConcurrentSearch : public ::testing::TestWithParam<Metric> {};

TEST_P(ConcurrentSearch, EveryThreadGetsTheSingleThreadResults) {
  constexpr std::size_t k = 10;
  constexpr std::size_t ef = 40;
  constexpr std::size_t threads = 8;
  const Matrix<float> base = random_matrix(1000, 16, 1);
  const Matrix<float> queries = random_matrix(50, 16, 2);
  Index index({.dims = 16, .metric = GetParam(), .capacity = 1000});
  index.add_batch(base);

  std::vector<std::vector<Neighbor>> expected;
  expected.reserve(queries.rows());
  for (std::size_t q = 0; q < queries.rows(); ++q) {
    expected.push_back(index.search(queries.row(q), k, ef));
  }

  std::atomic<std::size_t> wrong = 0;
  std::latch start(threads);
  {
    std::vector<std::jthread> pool;
    pool.reserve(threads);
    for (std::size_t t = 0; t < threads; ++t) {
      pool.emplace_back([&, t] {
        start.arrive_and_wait();
        for (std::size_t i = 0; i < 4 * queries.rows(); ++i) {
          const std::size_t q = (i + (t * 7)) % queries.rows();  // threads run different queries
          const bool ok =
              i % 2 == 0
                  ? same(index.search(queries.row(q), k, ef), expected[q])
                  : same(index.search_with_stats(queries.row(q), k, ef).neighbors, expected[q]);
          wrong += ok ? 0 : 1;
        }
      });
    }
  }
  EXPECT_EQ(wrong, 0U);
}

// A quantized index is read-only, so searches share the codes and the mapped rows.
TEST_P(ConcurrentSearch, QuantizedSearchesMatchTheSingleThreadResults) {
  constexpr std::size_t k = 10;
  constexpr std::size_t ef = 40;
  constexpr std::size_t threads = 8;
  const Matrix<float> base = random_matrix(1000, 16, 1);
  const Matrix<float> queries = random_matrix(50, 16, 2);
  Index index({.dims = 16, .metric = GetParam(), .capacity = 1000});
  index.add_batch(base);
  index.quantize(std::filesystem::temp_directory_path() /
                 std::format("vindex-conc-{}-{}.tmp", ::getpid(), static_cast<int>(GetParam())));

  std::vector<std::vector<Neighbor>> plain;
  std::vector<std::vector<Neighbor>> reranked;
  for (std::size_t q = 0; q < queries.rows(); ++q) {
    plain.push_back(index.search(queries.row(q), k, ef));
    reranked.push_back(index.search(queries.row(q), k, ef, 20));
  }

  std::atomic<std::size_t> wrong = 0;
  std::latch start(threads);
  {
    std::vector<std::jthread> pool;
    pool.reserve(threads);
    for (std::size_t t = 0; t < threads; ++t) {
      pool.emplace_back([&, t] {
        start.arrive_and_wait();
        for (std::size_t i = 0; i < 4 * queries.rows(); ++i) {
          const std::size_t q = (i + (t * 7)) % queries.rows();
          bool ok = false;
          switch (i % 3) {
            case 0:
              ok = same(index.search(queries.row(q), k, ef), plain[q]);
              break;
            case 1:
              ok = same(index.search(queries.row(q), k, ef, 20), reranked[q]);
              break;
            default:
              ok = same(index.search_with_stats(queries.row(q), k, ef, 20).neighbors, reranked[q]);
          }
          wrong += ok ? 0 : 1;
        }
      });
    }
  }
  EXPECT_EQ(wrong, 0U);
}

INSTANTIATE_TEST_SUITE_P(AllMetrics, ConcurrentSearch,
                         ::testing::Values(Metric::l2, Metric::inner_product, Metric::cosine));

std::string parallel_invariants(const Index& index) {
  return vindex::test::check_invariants(vindex::IndexInternals::graph(index), true);
}

/// Runs work(t) on `threads` threads, all released at the same moment.
template <class Work>
void run_together(std::size_t threads, const Work& work) {
  std::latch start(static_cast<std::ptrdiff_t>(threads));
  std::vector<std::jthread> pool;
  pool.reserve(threads);
  for (std::size_t t = 0; t < threads; ++t) {
    pool.emplace_back([&, t] {
      start.arrive_and_wait();
      work(t);
    });
  }
}

class ParallelBuild : public ::testing::TestWithParam<std::size_t> {};
INSTANTIATE_TEST_SUITE_P(Threads, ParallelBuild, ::testing::Values(2, 4, 8));

TEST_P(ParallelBuild, KeepsEveryInvariantAndVector) {
  const Matrix<float> base = random_matrix(1500, 8, 3);
  Index index({.dims = 8, .m = 4, .ef_construction = 40, .capacity = 1500});
  index.add_batch(base, GetParam());
  EXPECT_EQ(index.size(), 1500U);
  EXPECT_EQ(index.stats().size, 1500U);
  EXPECT_EQ(parallel_invariants(index), "");
  for (std::size_t i = 0; i < base.rows(); i += 10) {
    const auto found = index.search(base.row(i), 1, 1500);
    ASSERT_EQ(found.size(), 1U);
    EXPECT_EQ(found[0].label, i);
    EXPECT_EQ(found[0].distance, 0.0F);
  }
}

// Identical vectors and the smallest lists: every insert wants the same parent, so child slots run
// out and every list is pruned all the time. M = 2 also makes tall graphs, and many tiny builds
// race to raise the entry point.
TEST_P(ParallelBuild, SurvivesHubNodesAndEntryPointRaces) {
  const Matrix<float> same_point(60, 2);
  const Matrix<float> spread = random_matrix(60, 2, 4);
  for (std::uint64_t seed = 0; seed < 60; ++seed) {
    for (const Matrix<float>* base : {&same_point, &spread}) {
      Index index({.dims = 2, .m = 2, .ef_construction = 1, .capacity = 60, .seed = seed});
      index.add_batch(*base, GetParam());
      ASSERT_EQ(index.size(), 60U);
      ASSERT_EQ(parallel_invariants(index), "") << "seed " << seed;
      ASSERT_EQ(index.search(base->row(0), 60, 60).size(), 60U) << "seed " << seed;
    }
  }
}

TEST(ParallelBuildErrors, ZeroThreads) {
  Index index({.dims = 2, .capacity = 4});
  EXPECT_THROW(index.add_batch(Matrix<float>(2, 2), 0), vindex::InvalidArgument);
  EXPECT_EQ(index.size(), 0U);
}

TEST(ParallelBuildErrors, NestedStoreIsSingleThreaded) {
  vindex::detail::IndexCore<vindex::detail::NestedGraph> index({.dims = 2, .capacity = 4});
  EXPECT_THROW(index.add_batch(Matrix<float>(2, 2), 2), vindex::InvalidArgument);
  index.add_batch(Matrix<float>(2, 2), 1);
  EXPECT_EQ(index.size(), 2U);
}

// A visited set that runs out of memory once, after `countdown` more insertions.
class FailingVisited : public vindex::graph::GenerationVisited {
 public:
  using GenerationVisited::GenerationVisited;
  static inline std::atomic<int> countdown = -1;
  bool insert(std::uint32_t id) {
    if (countdown.load() >= 0 && countdown.fetch_sub(1) == 0) {
      throw std::bad_alloc();
    }
    return GenerationVisited::insert(id);
  }
};

TEST(ParallelBuildErrors, AFailingWorkerStopsTheBuildAndLeavesAValidIndex) {
  using Graph = vindex::graph::HnswGraph<vindex::graph::FlatLinkStore, FailingVisited>;
  const Matrix<float> base = random_matrix(400, 4, 5);
  for (const int after : {0, 500, 5000}) {
    vindex::detail::IndexCore<Graph> index({.dims = 4, .m = 4, .capacity = 500});
    FailingVisited::countdown = after;
    EXPECT_THROW(index.add_batch(base, 4), std::bad_alloc);
    FailingVisited::countdown = -1;
    EXPECT_LT(index.size(), 400U);
    EXPECT_EQ(vindex::test::check_invariants(index.graph(), true), "");
    EXPECT_EQ(index.stats().size, index.size());
    // The documented way to finish the batch: every row again, with its original label.
    const std::size_t inserted = index.size();
    std::size_t duplicates = 0;
    for (std::size_t i = 0; i < base.rows(); ++i) {
      try {
        index.add(base.row(i), i);
      } catch (const vindex::InvalidArgument&) {
        ++duplicates;
      }
    }
    EXPECT_EQ(duplicates, inserted);
    EXPECT_EQ(index.size(), 400U);
    EXPECT_EQ(vindex::test::check_invariants(index.graph(), true), "");
    EXPECT_EQ(index.search(base.row(0), 500, 500).size(), 400U);
  }
}

TEST(ConcurrentAdd, ADuplicateLabelSucceedsExactlyOnce) {
  const Matrix<float> base = random_matrix(200, 4, 6);
  Index index({.dims = 4, .m = 4, .capacity = 200});
  std::atomic<std::size_t> rejected = 0;
  run_together(4, [&](std::size_t) {
    for (std::size_t i = 0; i < 50; ++i) {
      try {
        index.add(base.row(i), i);
      } catch (const vindex::InvalidArgument&) {
        ++rejected;
      }
    }
  });
  EXPECT_EQ(index.size(), 50U);
  EXPECT_EQ(rejected, 150U);
  EXPECT_EQ(parallel_invariants(index), "");
}

TEST(ConcurrentAdd, StopsExactlyAtCapacity) {
  const Matrix<float> base = random_matrix(200, 4, 7);
  Index index({.dims = 4, .m = 4, .capacity = 130});
  std::atomic<std::size_t> rejected = 0;
  run_together(4, [&](std::size_t t) {
    for (std::size_t i = t * 50; i < (t + 1) * 50; ++i) {
      try {
        index.add(base.row(i), i);
      } catch (const vindex::InvalidArgument&) {
        ++rejected;
      }
    }
  });
  EXPECT_EQ(index.size(), 130U);
  EXPECT_EQ(rejected, 70U);
  EXPECT_EQ(parallel_invariants(index), "");
}

// Batches take the labels size(), size() + 1, ... so they only fit together if each one keeps all
// other writers out from its checks to its last insert.
TEST(ConcurrentAdd, BatchesAndSingleAddsKeepOutOfEachOthersWay) {
  const Matrix<float> batch = random_matrix(40, 4, 8);
  for (std::size_t round = 0; round < 30; ++round) {
    Index index({.dims = 4, .m = 4, .ef_construction = 20, .capacity = 200, .seed = round});
    std::atomic<std::size_t> errors = 0;
    run_together(4, [&](std::size_t t) {
      try {
        if (t < 3) {
          index.add_batch(batch, 2);
        } else {
          for (std::size_t i = 0; i < 40; ++i) {
            index.add(batch.row(i), 1000 + i);
          }
        }
      } catch (const vindex::InvalidArgument&) {
        ++errors;
      }
    });
    ASSERT_EQ(errors, 0U) << "round " << round;
    ASSERT_EQ(index.size(), 160U);
    ASSERT_EQ(parallel_invariants(index), "");
  }
}

TEST(ConcurrentAdd, CannotTakeALabelFromARunningBatch) {
  const Matrix<float> batch = random_matrix(2000, 8, 10);
  Index index({.dims = 8, .capacity = 2001});
  run_together(2, [&](std::size_t t) {
    if (t == 0) {
      EXPECT_NO_THROW(index.add_batch(batch, 2));
      return;
    }
    while (index.size() == 0) {  // until the batch has passed its checks
      std::this_thread::yield();
    }
    EXPECT_THROW(index.add(batch.row(0), 1999), vindex::InvalidArgument);  // the batch's last label
  });
  EXPECT_EQ(index.size(), 2000U);
}

/// What is wrong with a result list, or "": every label must be a row of `base`, listed once, in
/// order, with exactly the distance to that row (so the vector was complete when it was read).
std::string check_result(const std::vector<Neighbor>& found, std::span<const float> query,
                         const Matrix<float>& base) {
  std::vector<std::uint64_t> labels;
  labels.reserve(found.size());
  for (std::size_t i = 0; i < found.size(); ++i) {
    if (found[i].label >= base.rows()) {
      return "unknown label";
    }
    if (found[i].distance != vindex::distance::l2_sq(query, base.row(found[i].label))) {
      return "wrong distance";
    }
    if (i > 0 && found[i].distance < found[i - 1].distance) {
      return "not sorted";
    }
    labels.push_back(found[i].label);
  }
  std::ranges::sort(labels);
  return std::ranges::adjacent_find(labels) == labels.end() ? "" : "duplicate label";
}

/// Key "2" has i % 2 as its value, key "10" has i % 10.
std::vector<Tag> stress_tags(std::uint64_t i) {
  return {{.key = "2", .value = i % 2}, {.key = "10", .value = i % 10}};
}

// Searches, single adds, removes and batches on one index, over and over on small graphs so that
// threads collide. Runs for VINDEX_STRESS_SECONDS (default 2; nightly.yml: 600).
TEST(ConcurrencyStress, SearchesDuringInserts) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): read before any threads start
  const char* env = std::getenv("VINDEX_STRESS_SECONDS");
  const std::chrono::seconds duration(env != nullptr ? std::stoi(env) : 2);
  const auto end = std::chrono::steady_clock::now() + duration;
  constexpr std::size_t n = 600;
  constexpr std::size_t batch = 300;  // rows 0 .. batch - 1 go in as one add_batch
  constexpr std::size_t third = batch / 3;
  std::size_t rounds = 0;
  std::atomic<std::size_t> searches = 0;
  std::atomic<std::size_t> walked = 0;  // filtered searches that tried the graph
  const vindex::Filter odd{{"2", {std::uint64_t{1}}}};
  vindex::Filter not_ten{{"10", {}}};
  for (std::uint64_t i = 1; i < 10; ++i) {
    not_ten.front().any_of.emplace_back(i);
  }
  while (std::chrono::steady_clock::now() < end && !::testing::Test::HasFailure()) {
    const auto seed = static_cast<std::uint32_t>(rounds);
    const Matrix<float> base = random_matrix(n, 4, seed);
    Matrix<float> first(batch, 4);
    for (std::size_t i = 0; i < batch; ++i) {
      std::ranges::copy(base.row(i), first.row(i).begin());
    }
    std::vector<std::vector<Tag>> first_tags;
    first_tags.reserve(batch);
    for (std::size_t i = 0; i < batch; ++i) {
      first_tags.push_back(stress_tags(i));
    }
    Index index({.dims = 4, .m = 2, .ef_construction = 16, .capacity = n + third, .seed = seed});
    index.add_batch(first, first_tags, 3);
    // Of the batch, one thread removes every third label for good, and removes the next one but
    // adds it back.
    std::atomic<std::uint64_t> gone_below = 0;  // labels 0, 3, 6, ... below this are removed
    std::atomic<std::size_t> writing = 3;
    std::atomic<std::size_t> next = batch;
    run_together(7, [&](std::size_t t) {
      if (t == 6) {
        for (std::uint64_t label = 0; label < batch; label += 3) {
          EXPECT_TRUE(index.remove(label));
          gone_below = label + 1;
          EXPECT_TRUE(index.remove(label + 1));
          index.add(base.row(label + 1), label + 1, stress_tags(label + 1));
        }
        return;
      }
      if (t < 3) {
        for (std::size_t i = next++; i < n; i = next++) {
          index.add(base.row(i), i, stress_tags(i));
        }
        --writing;
        return;
      }
      for (std::size_t q = t; writing > 0; q = (q + 7) % n) {
        const std::uint64_t gone = gone_below;
        // Every other search has a filter: one that scans, or one that walks the graph first.
        const bool filtered = q % 2 == 1;
        const bool walks = q % 4 == 1;
        std::vector<Neighbor> found;
        if (walks) {
          auto r = index.search_filtered_with_stats(base.row(q), 10, 10, not_ten);
          walked += r.stats.visited > 0 ? 1U : 0U;
          found = std::move(r.neighbors);
        } else {
          found = filtered ? index.search_filtered(base.row(q), 10, 32, odd)
                           : index.search(base.row(q), 10, 32);
        }
        std::string problem = check_result(found, base.row(q), base);
        for (const Neighbor& f : found) {
          if (filtered && f.label % (walks ? 10 : 2) == 0) {
            problem = "a label that doesn't match the filter";
          }
          if (f.label < gone && f.label % 3 == 0) {
            problem = "a removed label";
          }
        }
        if (!problem.empty() || found.size() != 10) {  // far more than 10 are always live
          ADD_FAILURE() << "round " << rounds << ", " << found.size() << " results: " << problem;
          return;
        }
        ++searches;
      }
    });
    ASSERT_EQ(index.size(), n - third);
    ASSERT_EQ(index.removed(), 2 * third);
    ASSERT_EQ(parallel_invariants(index), "") << "round " << rounds;
    ASSERT_EQ(index.search(base.row(0), n, n).size(), n - third) << "round " << rounds;
    ++rounds;
  }
  std::cout << "[stress] " << rounds << " rounds, " << searches << " searches during inserts, "
            << walked << " walked the graph with a filter\n";
  EXPECT_GT(searches, 0U);
  EXPECT_GT(walked, 0U);
}

// Runs `hook` once, inside the next search of an insert.
class HookedVisited : public vindex::graph::GenerationVisited {
 public:
  using GenerationVisited::GenerationVisited;
  static inline std::function<void()> hook;
  bool insert(std::uint32_t id) {
    if (hook) {
      std::exchange(hook, nullptr)();
    }
    return GenerationVisited::insert(id);
  }
};

// The label is taken but its node isn't linked, and the insert may still fail: marking it as
// removed would leave a removed vector that never existed.
TEST(ConcurrentRemove, AVectorWhoseAddIsRunningIsNotThereYet) {
  using Graph = vindex::graph::HnswGraph<vindex::graph::FlatLinkStore, HookedVisited>;
  const Matrix<float> base = random_matrix(4, 4, 13);
  vindex::detail::IndexCore<Graph> index({.dims = 4, .m = 2, .capacity = 4});
  index.add(base.row(0), 0);
  index.add(base.row(1), 1);
  bool found = true;
  const auto remove_2 = [&] { std::jthread([&] { found = index.remove(2); }).join(); };

  HookedVisited::hook = [&] {
    remove_2();
    throw std::bad_alloc();
  };
  EXPECT_THROW(index.add(base.row(2), 2), std::bad_alloc);
  EXPECT_FALSE(found);
  EXPECT_EQ(index.size(), 2U);
  EXPECT_EQ(index.removed(), 0U);

  found = true;
  HookedVisited::hook = remove_2;
  index.add(base.row(2), 2);
  EXPECT_FALSE(found);
  EXPECT_EQ(index.size(), 3U);
  EXPECT_TRUE(index.remove(2));
}

// The results are chosen, then all of them are removed before the search returns: it must find the
// next best vectors, not come back empty.
TEST(ConcurrentRemove, ASearchThatLosesItsResultsSearchesAgain) {
  using Graph = vindex::graph::HnswGraph<vindex::graph::FlatLinkStore, HookedVisited>;
  constexpr std::size_t n = 40;
  constexpr std::size_t k = 5;
  const Matrix<float> base = random_matrix(n, 4, 14);
  vindex::detail::IndexCore<Graph> index({.dims = 4, .m = 4, .capacity = n});
  for (std::size_t i = 0; i < n; ++i) {
    index.add(base.row(i), i);
  }
  const std::vector<Neighbor> before = index.search(base.row(0), 2 * k, n);
  // ef = n visits everything, so at its last visit the search has all its results.
  std::size_t visits = 0;
  std::function<void()> count = [&] {
    ++visits;
    HookedVisited::hook = count;
  };
  HookedVisited::hook = count;
  (void)index.search(base.row(0), k, n);
  std::size_t left = visits;
  std::function<void()> remove_at_the_end = [&] {
    if (--left > 0) {
      HookedVisited::hook = remove_at_the_end;
      return;
    }
    for (std::size_t i = 0; i < k; ++i) {
      EXPECT_TRUE(index.remove(before[i].label));
    }
  };
  HookedVisited::hook = remove_at_the_end;
  const std::vector<Neighbor> found = index.search(base.row(0), k, n);
  HookedVisited::hook = nullptr;
  EXPECT_EQ(left, 0U);
  ASSERT_EQ(found.size(), k);
  for (std::size_t i = 0; i < k; ++i) {
    EXPECT_EQ(found[i].label, before[k + i].label);
  }
}

// The same for a filtered search, whose list of matches is then out of date too.
TEST(ConcurrentRemove, AFilteredSearchThatLosesItsResultsSearchesAgain) {
  using Graph = vindex::graph::HnswGraph<vindex::graph::FlatLinkStore, HookedVisited>;
  constexpr std::size_t n = 40;
  const Matrix<float> base = random_matrix(n, 4, 15);
  vindex::detail::IndexCore<Graph> index({.dims = 4, .m = 4, .capacity = n});
  for (std::size_t i = 0; i < n; ++i) {
    index.add(base.row(i), i, std::vector<Tag>{{.key = "odd", .value = i % 2}});
  }
  const vindex::Filter odd{{"odd", {std::uint64_t{1}}}};
  const auto search = [&](std::size_t k) {
    return index.search_filtered(base.row(0), k, n, odd, 0, vindex::filter::Strategy::traverse);
  };
  const std::vector<Neighbor> before = search(6);
  HookedVisited::hook = [&] {
    for (std::size_t i = 0; i < 3; ++i) {
      EXPECT_TRUE(index.remove(before[i].label));
    }
  };
  const std::vector<Neighbor> found = search(3);
  EXPECT_TRUE(same(found, {before.begin() + 3, before.end()}));
}

// A search lists id 6 as a match while its add() is running. That add() fails, and another vector
// gets the id before the search goes on.
TEST(ConcurrentAdd, AFilteredSearchDoesntReturnTheNextOwnerOfAnId) {
  using Graph = vindex::graph::HnswGraph<vindex::graph::FlatLinkStore, HookedVisited>;
  const Matrix<float> base = random_matrix(8, 4, 16);
  vindex::detail::IndexCore<Graph> index({.dims = 4, .m = 4, .capacity = 8});
  for (std::size_t i = 0; i < 6; ++i) {
    index.add(base.row(i), i);
  }
  const auto color = [](const char* value) {
    return std::vector<Tag>{{.key = "color", .value = value}};
  };
  std::latch listed(1);
  std::latch reused(1);
  std::vector<Neighbor> found;
  std::jthread search;
  HookedVisited::hook = [&] {
    HookedVisited::hook = [&] {
      listed.count_down();
      reused.wait();
    };
    search = std::jthread([&] {
      found = index.search_filtered(base.row(0), 8, 8, {{"color", {"red"}}}, 0,
                                    vindex::filter::Strategy::traverse);
    });
    listed.wait();
    throw std::bad_alloc();
  };
  EXPECT_THROW(index.add(base.row(6), 6, color("red")), std::bad_alloc);
  index.add(base.row(7), 7, color("blue"));
  reused.count_down();
  search.join();
  EXPECT_TRUE(found.empty()) << "returned label " << found.front().label;
  EXPECT_EQ(index.search_filtered(base.row(0), 8, 8, {{"color", {"blue"}}}).size(), 1U);
}

// Threads add and remove the same few labels. Each label is in the index as often as the calls that
// succeeded say.
TEST(ConcurrentRemove, RacingAddsAndRemovesOfOneLabelBalance) {
  const Matrix<float> base = random_matrix(8, 4, 11);
  for (std::size_t round = 0; round < 20; ++round) {
    Index index({.dims = 4, .m = 2, .ef_construction = 8, .capacity = 1000, .seed = round});
    std::array<std::atomic<int>, 8> balance{};
    run_together(4, [&](std::size_t t) {
      for (std::size_t i = 0; i < 200; ++i) {
        const std::size_t label = (i + t) % base.rows();
        if ((i / 8 + t) % 2 == 0) {
          try {
            index.add(base.row(label), label);
            ++balance.at(label);
          } catch (const vindex::InvalidArgument&) {
            continue;  // in use
          }
        } else if (index.remove(label)) {
          --balance.at(label);
        }
      }
    });
    std::size_t live = 0;
    for (std::size_t label = 0; label < base.rows(); ++label) {
      ASSERT_TRUE(balance.at(label) == 0 || balance.at(label) == 1) << "label " << label;
      live += static_cast<std::size_t>(balance.at(label).load());
    }
    ASSERT_EQ(index.size(), live);
    const auto found = index.search(base.row(0), 1000, 1000);
    ASSERT_EQ(found.size(), live);
    for (const Neighbor& f : found) {
      ASSERT_EQ(balance.at(f.label), 1);
    }
    ASSERT_EQ(parallel_invariants(index), "");
  }
}

// save() and compacted() see every remove() either completely or not at all, and searches on the
// old index continue.
TEST(ConcurrentRemove, SavesAndCompactionsBesideRemovesAndSearches) {
  constexpr std::size_t n = 400;
  const Matrix<float> base = random_matrix(n, 4, 12);
  const std::filesystem::path path = std::filesystem::temp_directory_path() /
                                     std::format("vindex-conc-remove-{}.vidx", ::getpid());
  Index index({.dims = 4, .m = 4, .ef_construction = 20, .capacity = n});
  index.add_batch(base);
  std::atomic<bool> done = false;
  // Labels are removed in order, so any snapshot holds exactly the labels from some point on.
  const auto check = [&](const Index& snapshot) {
    const auto found = snapshot.search(base.row(0), n, n);
    EXPECT_EQ(found.size(), snapshot.size());
    for (const Neighbor& f : found) {
      EXPECT_GE(f.label, n - snapshot.size());
    }
  };
  run_together(4, [&](std::size_t t) {
    if (t == 0) {
      for (std::uint64_t label = 0; label < n - 20; ++label) {
        EXPECT_TRUE(index.remove(label));
        std::this_thread::yield();
      }
      done = true;
    } else if (t == 1) {
      for (bool last = false; !last;) {  // at least once
        last = done;
        index.save(path);
        check(Index::load(path));
      }
    } else if (t == 2) {
      for (bool last = false; !last;) {
        last = done;
        check(index.compacted(2));
      }
    } else {
      for (std::size_t q = 0; !done; q = (q + 7) % n) {
        const std::string problem =
            check_result(index.search(base.row(q), 10, 32), base.row(q), base);
        EXPECT_EQ(problem, "");
      }
    }
  });
  std::filesystem::remove(path);
  EXPECT_EQ(index.size(), 20U);
}

// add_batch with several threads while others search: readers start on an empty index.
TEST(ConcurrencyStress, SearchesDuringAParallelBatch) {
  const Matrix<float> base = random_matrix(3000, 8, 9);
  Index index({.dims = 8, .m = 4, .ef_construction = 40, .capacity = 3000});
  std::atomic<bool> done = false;
  run_together(3, [&](std::size_t t) {
    if (t == 0) {
      index.add_batch(base, 3);
      done = true;
      return;
    }
    for (std::size_t q = t; !done; q = (q + 13) % base.rows()) {
      const std::string problem =
          check_result(index.search(base.row(q), 10, 32), base.row(q), base);
      if (!problem.empty()) {
        ADD_FAILURE() << problem;
        return;
      }
      EXPECT_LE(index.stats().size, base.rows());
    }
  });
  EXPECT_EQ(parallel_invariants(index), "");
}

}  // namespace
