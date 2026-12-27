// HNSW recall@10 on siftsmall against the provided ground truth (M2 acceptance: >= 0.95 at a
// stated ef), plus strong connectivity of the built graph (ADR 0012).
// Data location and skip rules: tests/test_data.hpp.
//
// Runs only in optimised builds (release and tsan presets; both run in `make test` and CI). The
// unoptimised ASan build takes 66 s to build this graph (Apple M5, 2026-12-09) and ctest runs
// serially, so it would dominate `make test-fast`. ASan still covers the graph code through
// tests/hnsw_property_test.cpp (random graphs, every insert checked).
//
// Measured (M=16, efC=200, seed=100; identical in every build, since the build is deterministic):
//   recall@10  ef=10: 0.935  ef=12: 0.954  ef=16: 0.969  ef=20: 0.979  ef=32: 0.993  ef=128: 0.999
// The assertion is exactly 0.969 at ef=16. The test prints the full curve.
#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iostream>
#include <limits>
#include <numeric>
#include <optional>
#include <string>
#include <vector>

#include "distance/distance.hpp"
#include "filter/planner.hpp"
#include "graph_invariants.hpp"
#include "index_core.hpp"
#include "index_files.hpp"
#include "index_internal.hpp"
#include "quant/scalar_quantizer.hpp"
#include "temp_dir.hpp"
#include "test_data.hpp"
#include "vindex/brute_force.hpp"
#include "vindex/data.hpp"
#include "vindex/filter.hpp"
#include "vindex/index.hpp"
#include "vindex/recall.hpp"

// gcc defines a macro, clang has a feature test.
#ifdef __SANITIZE_THREAD__
#define VINDEX_TSAN
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define VINDEX_TSAN
#endif
#endif

namespace {

namespace fs = std::filesystem;

double recall_at(const vindex::Index& index, const vindex::Matrix<float>& queries,
                 const vindex::Matrix<std::uint32_t>& gt, std::size_t ef,
                 std::size_t rerank_k = 0) {
  constexpr std::size_t k = 10;
  const vindex::SearchResult r = index.search(queries, k, ef, rerank_k);
  vindex::Matrix<std::uint32_t> ids(queries.rows(), k);
  for (std::size_t q = 0; q < queries.rows(); ++q) {
    for (std::size_t c = 0; c < k; ++c) {
      ids.row(q)[c] = static_cast<std::uint32_t>(r.labels.row(q)[c]);  // labels are row ids
    }
  }
  return vindex::recall_at_k(ids, gt, k);
}

/// FNV-1a over everything that defines the graph: entry point, levels, parents and lists.
template <class Graph>
std::uint64_t graph_digest(const Graph& g) {
  std::uint64_t h = 14695981039346656037U;
  const auto mix = [&h](std::uint64_t x) { h = (h ^ x) * 1099511628211U; };
  mix(g.entry_point());
  for (std::uint32_t id = 0; id < g.size(); ++id) {
    mix(g.level(id));
    mix(g.parent(id));
    for (std::size_t lc = 0; lc <= g.level(id); ++lc) {
      const auto list = g.neighbors(id, lc);
      mix(list.size());
      for (const std::uint32_t n : list) {
        mix(n);
      }
    }
  }
  return h;
}

constexpr std::size_t asserted_ef = 16;

// Searches the index's graph over int8 codes of its vectors (no re-rank yet) and returns the top
// `n` node ids (= base row ids) of every query.
template <class Graph>
vindex::Matrix<std::uint32_t> search_codes(const Graph& graph,
                                           const vindex::quant::ScalarQuantizer& quantizer,
                                           const vindex::Matrix<std::int8_t>& codes,
                                           const vindex::Matrix<float>& queries, std::size_t n,
                                           std::size_t ef) {
  vindex::Matrix<std::uint32_t> ids(queries.rows(), n);
  std::vector<std::int8_t> query(queries.dims());
  for (std::size_t q = 0; q < queries.rows(); ++q) {
    quantizer.encode(queries.row(q), query);
    const auto found = graph.search(query, n, ef, codes);
    for (std::size_t c = 0; c < found.size(); ++c) {
      ids.row(q)[c] = found[c].second;
    }
  }
  return ids;
}

std::optional<std::string> missing_siftsmall(const fs::path& dir) {
  for (const char* file :
       {"siftsmall_base.fvecs", "siftsmall_query.fvecs", "siftsmall_groundtruth.ivecs"}) {
    if (auto why = vindex::test::missing_data(dir / file)) {
      return why;
    }
  }
  return std::nullopt;
}

TEST(RecallHnswSiftsmall, RecallAt10AtLeast095) {
#ifndef NDEBUG
  GTEST_SKIP() << "unoptimised build (66 s under ASan); runs in the release and tsan builds";
#endif
  const fs::path dir = vindex::test::data_dir() / "siftsmall";
  if (const auto why = missing_siftsmall(dir)) {
    GTEST_SKIP() << *why;
  }
  const auto base = vindex::load_fvecs(dir / "siftsmall_base.fvecs", 128);
  const auto queries = vindex::load_fvecs(dir / "siftsmall_query.fvecs", 128);
  const auto gt = vindex::load_ivecs(dir / "siftsmall_groundtruth.ivecs");
  ASSERT_EQ(base.rows(), 10'000U);

  vindex::Index index(vindex::IndexParams{
      .dims = 128, .m = 16, .ef_construction = 200, .capacity = base.rows(), .seed = 100});
  const auto t0 = std::chrono::steady_clock::now();
  index.add_batch(base);
  const auto t1 = std::chrono::steady_clock::now();

  std::string curve;
  for (const std::size_t ef : {10U, 12U, 16U, 20U, 24U, 32U, 48U, 64U, 128U}) {
    curve += std::format(" ef={}:{:.3f}", ef, recall_at(index, queries, gt, ef));
  }
  std::cout << std::format(
      "[siftsmall M=16 efC=200 seed=100] build {:.2f} s; parent fallbacks {}; recall@10{}\n",
      std::chrono::duration<double>(t1 - t0).count(),
      vindex::IndexInternals::graph(index).parent_fallbacks(), curve);

  // Exact: SIFT distances don't round, so every kernel builds the same graph (ADR 0002).
  EXPECT_NEAR(recall_at(index, queries, gt, asserted_ef), 0.969, 1e-9) << "at ef=" << asserted_ef;
  EXPECT_EQ(vindex::test::check_invariants(vindex::IndexInternals::graph(index)), "");
  // One thread must keep building exactly the graph it built before M6 (recorded at 35c4a6f).
  EXPECT_EQ(graph_digest(vindex::IndexInternals::graph(index)), 6757497226474417450U);

  // M8: a saved and reloaded index is the same graph and gives the same results.
  const vindex::test::TempDir saved;
  index.save(saved.file("siftsmall.vidx"));
  {
    const vindex::Index loaded = vindex::Index::load(saved.file("siftsmall.vidx"));
    EXPECT_EQ(graph_digest(vindex::IndexInternals::graph(loaded)), 6757497226474417450U);
    EXPECT_EQ(vindex::test::index_diff(index, loaded, queries), "");
    EXPECT_NEAR(recall_at(loaded, queries, gt, asserted_ef), 0.969, 1e-9);
    const vindex::Index mapped = vindex::Index::open_mmap(saved.file("siftsmall.vidx"));
    EXPECT_EQ(vindex::test::index_diff(index, mapped, queries), "");
  }

  // M7a: the same graph searched over int8 codes (ADR 0004).
  const auto& graph = vindex::IndexInternals::graph(index);
  const auto& vectors = vindex::IndexInternals::vectors(index);
  const auto quantizer =
      vindex::quant::ScalarQuantizer::train(vindex::Metric::l2, vectors, base.rows());
  vindex::Matrix<std::int8_t> codes(base.rows(), 128);
  for (std::size_t i = 0; i < base.rows(); ++i) {
    quantizer.encode(vectors.row(i), codes.row(i));
  }
  std::string code_curve;
  for (const std::size_t ef : {10U, 16U, 32U, 64U, 128U}) {
    const auto ids = search_codes(graph, quantizer, codes, queries, 10, ef);
    code_curve += std::format(" ef={}:{:.3f}", ef, vindex::recall_at_k(ids, gt, 10));
  }
  const auto top50 = search_codes(graph, quantizer, codes, queries, 50, 64);
  std::size_t contained = 0;
  for (std::size_t q = 0; q < queries.rows(); ++q) {
    const auto found = top50.row(q);
    for (std::size_t c = 0; c < 10; ++c) {
      contained += std::ranges::find(found, gt.row(q)[c]) != found.end() ? 1U : 0U;
    }
  }
  const double containment =
      static_cast<double>(contained) / static_cast<double>(queries.rows() * 10);
  std::cout << std::format(
      "[int8, no re-rank] recall@10{}; true top 10 in top 50 at ef=64: {:.3f}\n", code_curve,
      containment);
  EXPECT_GE(vindex::recall_at_k(search_codes(graph, quantizer, codes, queries, 10, 64), gt, 10),
            0.97);
  EXPECT_GE(containment, 0.99);

  // M7b: quantize this index and re-rank from the mapped f32 rows. Same graph throughout.
  const double f32_at_64 = recall_at(index, queries, gt, 64);
  const double f32_at_128 = recall_at(index, queries, gt, 128);
  index.quantize(fs::temp_directory_path() / std::format("vindex-recall-{}.tmp", ::getpid()));
  std::string rerank_curve;
  for (const std::size_t rerank_k : {0U, 20U, 50U, 100U}) {
    rerank_curve +=
        std::format(" rerank_k={}:{:.3f}", rerank_k, recall_at(index, queries, gt, 64, rerank_k));
  }
  std::cout << std::format("[int8] recall@10 at ef=64 (f32 {:.3f}){}\n", f32_at_64, rerank_curve);
  index.save(saved.file("siftsmall-int8.vidx"));
  EXPECT_EQ(vindex::test::index_diff(index, vindex::Index::load(saved.file("siftsmall-int8.vidx")),
                                     queries),
            "");
  EXPECT_EQ(vindex::test::index_diff(
                index, vindex::Index::open_mmap(saved.file("siftsmall-int8.vidx")), queries),
            "");
  EXPECT_GE(recall_at(index, queries, gt, 64, 50), f32_at_64 - 0.005);
  EXPECT_GE(recall_at(index, queries, gt, 128, 50), f32_at_128 - 0.005);
}

// M9: recall and work per query after removals, before and after compaction (ADR 0005). Prints the
// table in docs/progress/M9-deletes-filters/results.md.
TEST(RecallHnswSiftsmall, RemovalsAndCompactionKeepRecall) {
#ifndef NDEBUG
  GTEST_SKIP() << "unoptimised build; runs in the release build";
#endif
#ifdef VINDEX_TSAN
  GTEST_SKIP() << "one thread only, and two minutes under TSan; runs in the release build";
#endif
  const fs::path dir = vindex::test::data_dir() / "siftsmall";
  if (const auto why = missing_siftsmall(dir)) {
    GTEST_SKIP() << *why;
  }
  const auto base = vindex::load_fvecs(dir / "siftsmall_base.fvecs", 128);
  const auto queries = vindex::load_fvecs(dir / "siftsmall_query.fvecs", 128);
  const std::size_t n = base.rows();
  const vindex::IndexParams params{
      .dims = 128, .m = 16, .ef_construction = 200, .capacity = n, .seed = 100};
  constexpr std::array<std::size_t, 3> efs{16, 32, 64};

  // Recall@10 at each ef, and the mean number of distances per query.
  const auto report = [&](const std::string& name, const vindex::Index& index,
                          const std::vector<std::uint32_t>& live) {
    vindex::Matrix<float> rows(live.size(), 128);
    for (std::size_t i = 0; i < live.size(); ++i) {
      std::ranges::copy(base.row(live[i]), rows.row(i).begin());
    }
    auto truth = vindex::brute_force_knn(rows, queries, 10, vindex::Metric::l2, 4).ids;
    for (std::size_t q = 0; q < queries.rows(); ++q) {
      for (std::uint32_t& id : truth.row(q)) {
        id = live[id];
      }
    }
    std::array<double, efs.size()> recall{};
    std::string line = std::format("[{}]", name);
    for (std::size_t e = 0; e < efs.size(); ++e) {
      recall[e] = recall_at(index, queries, truth, efs[e]);
      std::size_t distances = 0;
      for (std::size_t q = 0; q < queries.rows(); ++q) {
        distances +=
            index.search_with_stats(queries.row(q), 10, efs[e]).stats.distance_computations;
      }
      line += std::format(" ef={}: {:.3f} ({} distances)", efs[e], recall[e],
                          distances / queries.rows());
    }
    std::cout << line << '\n';
    return recall;
  };

  // One thread everywhere, so the numbers are the same on every run.
  vindex::Index index(params);
  index.add_batch(base);
  std::vector<std::uint32_t> live(n);
  std::iota(live.begin(), live.end(), 0U);
  (void)report("nothing removed", index, live);
  for (const std::size_t percent : {10U, 20U, 50U}) {
    // Spreads the removed ids evenly. Each step also removes what the one before did.
    std::erase_if(live, [&](std::uint32_t id) {
      const bool out = id * 19ULL % 100 < percent;
      index.remove(out ? id : vindex::no_label);
      return out;
    });
    ASSERT_EQ(index.size(), live.size());
    ASSERT_EQ(live.size(), n / 100 * (100 - percent));
    const vindex::Index compact = index.compacted();
    vindex::Index fresh(params);
    for (const std::uint32_t id : live) {
      fresh.add(base.row(id), id);
    }
    EXPECT_EQ(graph_digest(vindex::IndexInternals::graph(compact)),
              graph_digest(vindex::IndexInternals::graph(fresh)));
    const auto before = report(std::format("{}% removed", percent), index, live);
    const auto after = report(std::format("{}% removed, compacted", percent), compact, live);
    for (std::size_t e = 0; e < efs.size(); ++e) {
      EXPECT_GE(before[e], after[e] - 0.01) << percent << "% ef " << efs[e];
    }
  }

  // New vectors link to removed ones: the first half is removed before the second half is added.
  vindex::Index churned(params);
  vindex::Index fresh(params);
  live.clear();
  for (std::uint32_t id = 0; id < n / 2; ++id) {
    churned.add(base.row(id), id);
  }
  for (std::uint32_t id = 0; id < n / 2; ++id) {
    churned.remove(id);
  }
  for (auto id = static_cast<std::uint32_t>(n / 2); id < n; ++id) {
    churned.add(base.row(id), id);
    fresh.add(base.row(id), id);
    live.push_back(id);
  }
  const auto after = report("second half added after the first was removed", churned, live);
  const auto rebuilt = report("second half alone", fresh, live);
  for (std::size_t e = 0; e < efs.size(); ++e) {
    EXPECT_GE(after[e], rebuilt[e] - 0.01) << "ef " << efs[e];
  }
}

// M9b acceptance (ADR 0006). For every share of matching vectors: the planner reaches recall@10 of
// 0.95 with at most 1.25 times the distances of the better single strategy at that recall. For
// matches far from the query ("region"), only the recall is required.
TEST(RecallHnswSiftsmall, FilteredSearchesReachTheRecallForLittleWork) {
#ifndef NDEBUG
  GTEST_SKIP() << "unoptimised build; runs in the release build";
#endif
#ifdef VINDEX_TSAN
  GTEST_SKIP() << "one thread only; runs in the release build";
#endif
  using vindex::filter::Strategy;
  const fs::path dir = vindex::test::data_dir() / "siftsmall";
  if (const auto why = missing_siftsmall(dir)) {
    GTEST_SKIP() << *why;
  }
  const auto base = vindex::load_fvecs(dir / "siftsmall_base.fvecs", 128);
  const auto queries = vindex::load_fvecs(dir / "siftsmall_query.fvecs", 128);
  const std::size_t n = base.rows();
  constexpr std::array<std::size_t, 4> per_mille{500, 100, 20, 5};
  // "random" ranks the vectors evenly over the data, "region" by distance to vector 0.
  std::vector<std::size_t> by_distance(n);
  std::iota(by_distance.begin(), by_distance.end(), std::size_t{0});
  std::ranges::sort(by_distance, {}, [&](std::size_t id) noexcept {
    return vindex::distance::l2_sq(base.row(0), base.row(id));
  });
  std::vector<std::vector<vindex::Tag>> tags(n);
  for (std::size_t rank = 0; rank < n; ++rank) {
    for (const std::uint64_t share : per_mille) {
      if (rank < n * share / 1000) {
        tags[rank * 7919 % n].push_back({.key = "random", .value = share});
        tags[by_distance[rank]].push_back({.key = "region", .value = share});
      }
    }
  }
  vindex::detail::IndexCore<vindex::DefaultGraph> index(
      {.dims = 128, .m = 16, .ef_construction = 200, .capacity = n, .seed = 100});
  index.add_batch(base, tags, 1);

  for (const std::string kind : {"random", "region"}) {
    for (const std::uint64_t share : per_mille) {
      const vindex::Filter filter{{kind, {share}}};
      // Mean distances per query at the first ef that reaches the recall.
      const auto cost = [&](Strategy strategy) {
        for (const std::size_t ef : {10U, 12U, 16U, 20U, 24U, 32U, 48U, 64U, 128U, 256U}) {
          std::size_t hits = 0;
          std::size_t distances = 0;
          std::size_t wanted = 0;
          for (std::size_t q = 0; q < queries.rows(); ++q) {
            const auto truth =
                index.search_filtered(queries.row(q), 10, 1, filter, 0, Strategy::scan);
            const auto got =
                index.search_filtered_with_stats(queries.row(q), 10, ef, filter, 0, strategy);
            EXPECT_EQ(got.neighbors.size(), 10U);
            distances += got.stats.distance_computations;
            wanted += truth.size();
            for (const auto& f : got.neighbors) {
              hits += f.distance <= truth.back().distance ? 1U : 0U;
            }
          }
          if (static_cast<double>(hits) >= 0.95 * static_cast<double>(wanted)) {
            return static_cast<double>(distances) / static_cast<double>(queries.rows());
          }
        }
        return std::numeric_limits<double>::infinity();
      };
      const double planner = cost(Strategy::automatic);
      const double traverse = cost(Strategy::traverse);
      const double scan = cost(Strategy::scan);
      std::cout << std::format(
          "[{} {:.1f}%] distances at recall@10 >= 0.95: planner {:.0f}, graph {:.0f}, scan "
          "{:.0f}\n",
          kind, static_cast<double>(share) / 10.0, planner, traverse, scan);
      EXPECT_TRUE(std::isfinite(planner));
      if (kind == "random") {
        EXPECT_LE(planner, 1.25 * std::min(traverse, scan)) << share;
      }
    }
  }
}

// M6: timing changes the graph a parallel build makes, but not how good it is.
TEST(RecallHnswSiftsmall, ParallelBuildsMatchSingleThreadRecall) {
#ifndef NDEBUG
  GTEST_SKIP() << "unoptimised build; runs in the release and tsan builds";
#endif
  const fs::path dir = vindex::test::data_dir() / "siftsmall";
  if (const auto why = missing_siftsmall(dir)) {
    GTEST_SKIP() << *why;
  }
  const auto base = vindex::load_fvecs(dir / "siftsmall_base.fvecs", 128);
  const auto queries = vindex::load_fvecs(dir / "siftsmall_query.fvecs", 128);
  const auto gt = vindex::load_ivecs(dir / "siftsmall_groundtruth.ivecs");
  const vindex::IndexParams params{
      .dims = 128, .m = 16, .ef_construction = 200, .capacity = base.rows(), .seed = 100};
  vindex::Index single(params);
  single.add_batch(base);
  constexpr std::array<std::size_t, 5> efs{10, 16, 32, 64, 128};
  // With more threads than cores, one build's recall at ef 10 has a standard deviation of about
  // 0.005: the mean of 5 once missed the limit below by chance.
  constexpr int builds = 20;
  std::array<double, efs.size()> mean{};
  for (int build = 0; build < builds; ++build) {
    vindex::Index parallel(params);
    parallel.add_batch(base, 8);
    EXPECT_EQ(vindex::test::check_invariants(vindex::IndexInternals::graph(parallel), true), "");
    for (std::size_t e = 0; e < efs.size(); ++e) {
      const double recall = recall_at(parallel, queries, gt, efs[e]);
      if (build < 5) {  // the more single builds, the likelier an outlier
        EXPECT_GE(recall, recall_at(single, queries, gt, efs[e]) - 0.02) << "ef " << efs[e];
      }
      mean[e] += recall / builds;
    }
  }
  // The mean, because one build of 10K vectors can move by more than 0.01 on its own: so does a
  // single-threaded one with another seed (docs/progress/M6-concurrency/results.md).
  for (std::size_t e = 0; e < efs.size(); ++e) {
    EXPECT_NEAR(mean[e], recall_at(single, queries, gt, efs[e]), 0.01) << "ef " << efs[e];
  }
}

}  // namespace
