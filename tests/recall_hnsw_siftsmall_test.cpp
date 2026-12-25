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
#include <cstdint>
#include <filesystem>
#include <format>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

#include "distance/distance.hpp"
#include "graph_invariants.hpp"
#include "index_files.hpp"
#include "index_internal.hpp"
#include "quant/scalar_quantizer.hpp"
#include "temp_dir.hpp"
#include "test_data.hpp"
#include "vindex/data.hpp"
#include "vindex/index.hpp"
#include "vindex/recall.hpp"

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
  constexpr int builds = 5;
  std::array<double, efs.size()> mean{};
  for (int build = 0; build < builds; ++build) {
    vindex::Index parallel(params);
    parallel.add_batch(base, 8);
    EXPECT_EQ(vindex::test::check_invariants(vindex::IndexInternals::graph(parallel), true), "");
    for (std::size_t e = 0; e < efs.size(); ++e) {
      const double recall = recall_at(parallel, queries, gt, efs[e]);
      EXPECT_GE(recall, recall_at(single, queries, gt, efs[e]) - 0.02) << "ef " << efs[e];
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
