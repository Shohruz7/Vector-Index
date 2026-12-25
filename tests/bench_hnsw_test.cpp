// vindex-bench --algorithm hnsw (M3): argument rules, QPS sampling (spread, reruns, unstable),
// the .npy writer, and the run document on a tiny dataset. The siftsmall check runs only in
// optimised builds (see tests/recall_hnsw_siftsmall_test.cpp for why).
#include <gtest/gtest.h>
#include <unistd.h>  // getpid: ctest may run tests in parallel

#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "bench_args.hpp"
#include "bench_env.hpp"
#include "bench_run.hpp"
#include "distance/distance.hpp"
#include "test_data.hpp"
#include "vecs_writer.hpp"
#include "vindex/brute_force.hpp"
#include "vindex/data.hpp"
#include "vindex/error.hpp"
#include "vindex/index.hpp"
#include "vindex/recall.hpp"

namespace {

namespace fs = std::filesystem;
using vindex::InvalidArgument;
using vindex::bench::measure_qps;
using vindex::bench::QpsSampling;

vindex::bench::BenchArgs parse(std::vector<std::string_view> args) {
  return vindex::bench::parse_args(args);
}

// ---- arguments ----

TEST(BenchHnswArgs, DefaultsAreTheSpecSweep) {
  const auto a = parse({"--dataset", "s", "--algorithm", "hnsw"});
  EXPECT_EQ(a.algorithm, "hnsw");
  EXPECT_EQ(a.m, 16U);
  EXPECT_EQ(a.ef_construction, 200U);
  EXPECT_EQ(a.seed, 100U);
  EXPECT_EQ(a.ef_search,
            (std::vector<std::size_t>{10, 16, 24, 32, 48, 64, 96, 128, 192, 256, 400}));
  EXPECT_EQ(a.min_sample_seconds, 0.0);
  EXPECT_EQ(a.spread_threshold, 0.10);
  EXPECT_EQ(a.max_reruns, 2U);
  EXPECT_FALSE(a.ids_dir.has_value());
  EXPECT_EQ(parse({"--dataset", "s"}).algorithm, "bruteforce");
}

TEST(BenchHnswArgs, AllFlags) {
  const auto a = parse({"--dataset",
                        "s",
                        "--algorithm",
                        "hnsw",
                        "--m",
                        "32",
                        "--ef-construction",
                        "400",
                        "--ef-search",
                        "10,64,400",
                        "--seed",
                        "7",
                        "--min-sample-seconds",
                        "1.5",
                        "--spread-threshold",
                        "0.2",
                        "--max-reruns",
                        "0",
                        "--ids-dir",
                        "x"});
  EXPECT_EQ(a.m, 32U);
  EXPECT_EQ(a.ef_construction, 400U);
  EXPECT_EQ(a.ef_search, (std::vector<std::size_t>{10, 64, 400}));
  EXPECT_EQ(a.seed, 7U);
  EXPECT_EQ(a.min_sample_seconds, 1.5);
  EXPECT_EQ(a.spread_threshold, 0.2);
  EXPECT_EQ(a.max_reruns, 0U);
  EXPECT_EQ(a.ids_dir, fs::path("x"));
}

TEST(BenchHnswArgs, Rejects) {
  const auto bad = [](std::vector<std::string_view> extra) {
    std::vector<std::string_view> args{"--dataset", "s", "--algorithm", "hnsw"};
    args.insert(args.end(), extra.begin(), extra.end());
    EXPECT_THROW((void)parse(args), InvalidArgument) << extra.front() << " " << extra.back();
  };
  EXPECT_THROW((void)parse({"--dataset", "s", "--algorithm", "ivf"}), InvalidArgument);
  bad({"--threads", "2"});  // single-threaded until M6
  bad({"--m", "1"});
  bad({"--ef-construction", "0"});
  bad({"--ef-search", ""});
  bad({"--ef-search", "10,,16"});
  bad({"--ef-search", "10,"});
  bad({"--ef-search", "a"});
  bad({"--ef-search", "16,8"});  // 8 < k = 10
  bad({"--k", "20", "--ef-search", "16"});
  bad({"--min-sample-seconds", "-1"});
  bad({"--min-sample-seconds", "1e3"});
  bad({"--min-sample-seconds", "x"});
  bad({"--spread-threshold", "0"});
  bad({"--spread-threshold", " 0.1"});
  bad({"--max-reruns", "-1"});
  bad({"--quant", "int4"});
  bad({"--rerank-k", "20"});                    // needs --quant int8
  bad({"--quant", "none", "--rerank-k", "0"});  // the same
  bad({"--quant", "int8", "--rerank-k", "9"});  // between 1 and k - 1
  bad({"--quant", "int8", "--rerank-k", "20,20"});
  bad({"--quant", "int8", "--rerank-k", ""});
  bad({"--open-mode", "mmap"});  // needs --open-index
  bad({"--open-index", "f", "--open-mode", "copy"});
  bad({"--open-index", "f", "--m", "16"});  // the file decides
  bad({"--open-index", "f", "--quant", "int8"});
  bad({"--open-index", "f", "--save-index", "d"});
  bad({"--save-index", "d", "--variant", "links=nested"});
}

TEST(BenchHnswArgs, QuantAndRerankDepths) {
  const auto none = parse({"--dataset", "s", "--algorithm", "hnsw"});
  EXPECT_EQ(none.quant, "none");
  // --k after --rerank-k: the depths are checked against the final k.
  const auto a =
      parse({"--dataset", "s", "--algorithm", "hnsw", "--quant", "int8", "--rerank-k", "0,10,20"});
  EXPECT_EQ(a.quant, "int8");
  EXPECT_EQ(a.rerank_k, (std::vector<std::size_t>{0, 10, 20}));
  EXPECT_THROW((void)parse({"--dataset", "s", "--algorithm", "hnsw", "--quant", "int8",
                            "--rerank-k", "10", "--k", "11", "--ef-search", "16"}),
               InvalidArgument);
}

TEST(BenchHnswArgs, SaveAndOpen) {
  const auto save = parse({"--dataset", "s", "--algorithm", "hnsw", "--save-index", "d"});
  EXPECT_EQ(save.save_index, fs::path("d"));
  EXPECT_FALSE(save.open_index);
  const auto open = parse({"--dataset", "s", "--algorithm", "hnsw", "--open-index", "f",
                           "--open-mode", "mmap", "--rerank-k", "50"});
  EXPECT_EQ(open.open_index, fs::path("f"));
  EXPECT_EQ(open.open_mode, "mmap");
}

TEST(BenchHnswArgs, EfBelowKMessageNamesBothFlags) {
  try {
    (void)parse({"--dataset", "s", "--algorithm", "hnsw", "--ef-search", "5"});
    FAIL();
  } catch (const InvalidArgument& e) {
    const std::string msg = e.what();
    EXPECT_NE(msg.find("--ef-search"), std::string::npos) << msg;
    EXPECT_NE(msg.find("--k"), std::string::npos) << msg;
  }
}

// ---- QPS sampling ----

// A pass function that returns scripted durations in order.
struct Script {
  std::vector<double> durations;
  std::size_t next = 0;
  double operator()() {
    EXPECT_LT(next, durations.size()) << "pass called more often than scripted";
    return next < durations.size() ? durations[next++] : 1.0;
  }
};

TEST(MeasureQps, StablePointNeedsNoRerun) {
  Script s{.durations = {1.0, 1.0, 1.0}};
  const auto r = measure_qps([&s] { return s(); }, 100, QpsSampling{.runs = 3});
  EXPECT_EQ(r.samples, (std::vector<double>{100.0, 100.0, 100.0}));
  EXPECT_EQ(r.median, 100.0);
  EXPECT_EQ(r.spread, 0.0);
  EXPECT_EQ(r.reruns, 0U);
  EXPECT_TRUE(r.earlier_samples.empty());
  EXPECT_FALSE(r.unstable);
}

TEST(MeasureQps, NoisyAttemptIsResampledAndKept) {
  // Attempt 1: 100, 50, 100 QPS -> spread 0.5. Attempt 2: all 100 -> stable.
  Script s{.durations = {1.0, 2.0, 1.0, 1.0, 1.0, 1.0}};
  const auto r =
      measure_qps([&s] { return s(); }, 100, QpsSampling{.runs = 3, .spread_threshold = 0.1});
  EXPECT_EQ(r.reruns, 1U);
  ASSERT_EQ(r.earlier_samples.size(), 1U);
  EXPECT_EQ(r.earlier_samples[0], (std::vector<double>{100.0, 50.0, 100.0}));
  EXPECT_EQ(r.median, 100.0);
  EXPECT_FALSE(r.unstable);
}

TEST(MeasureQps, StillNoisyAfterMaxRerunsIsUnstable) {
  Script s{.durations = {1.0, 2.0, 1.0, 2.0, 1.0, 2.0}};
  const auto r = measure_qps([&s] { return s(); }, 10,
                             QpsSampling{.runs = 2, .spread_threshold = 0.1, .max_reruns = 2});
  EXPECT_EQ(r.reruns, 2U);
  EXPECT_EQ(r.earlier_samples.size(), 2U);
  EXPECT_TRUE(r.unstable);
  EXPECT_DOUBLE_EQ(r.spread, (10.0 - 5.0) / 7.5);
}

TEST(MeasureQps, SpreadExactlyAtTheThresholdIsAccepted) {
  // Durations 1, 1, 0.5 s for 100 queries: 100, 100, 200 QPS, median 100, spread (200-100)/100
  // = 1.0 exactly (every value is exact in binary). spread <= threshold, so no rerun.
  Script s{.durations = {1.0, 1.0, 0.5}};
  const auto r =
      measure_qps([&s] { return s(); }, 100, QpsSampling{.runs = 3, .spread_threshold = 1.0});
  EXPECT_DOUBLE_EQ(r.spread, 1.0);
  EXPECT_EQ(r.reruns, 0U);
  EXPECT_FALSE(r.unstable);
}

TEST(MeasureQps, SpreadJustAboveTheThresholdIsResampled) {
  Script s{.durations = {1.0, 1.0, 0.5, 1.0, 1.0, 1.0}};
  const auto r =
      measure_qps([&s] { return s(); }, 100, QpsSampling{.runs = 3, .spread_threshold = 0.999});
  EXPECT_EQ(r.reruns, 1U);
  EXPECT_FALSE(r.unstable);
}

TEST(ParseArgs, HnswOnlyFlagsAreRejectedForBruteForce) {
  const std::vector<std::string_view> args = {"--dataset", "siftsmall", "--m", "16"};
  EXPECT_THROW((void)vindex::bench::parse_args(args), vindex::InvalidArgument);
}

TEST(MeasureQps, MinSampleSecondsRepeatsTheQuerySet) {
  // Each pass takes 0.3 s; a sample needs >= 1 s, so 4 passes (1.2 s) of 50 queries each.
  Script s{.durations = std::vector<double>(8, 0.3)};
  const auto r =
      measure_qps([&s] { return s(); }, 50, QpsSampling{.runs = 2, .min_sample_seconds = 1.0});
  ASSERT_EQ(r.samples.size(), 2U);
  EXPECT_DOUBLE_EQ(r.samples[0], 200.0 / 1.2);
  EXPECT_EQ(s.next, 8U);
}

TEST(MeasureQps, RejectsZeroRunsOrQueries) {
  Script s{.durations = {1.0}};
  EXPECT_THROW((void)measure_qps([&s] { return s(); }, 0, QpsSampling{}), InvalidArgument);
  EXPECT_THROW((void)measure_qps([&s] { return s(); }, 1, QpsSampling{.runs = 0}), InvalidArgument);
}

// ---- .npy writer ----

TEST(WriteNpy, HeaderAndLittleEndianData) {
  const fs::path path =
      fs::temp_directory_path() / std::format("vindex-npy-test-{}", ::getpid()) / "ids.npy";
  fs::remove_all(path.parent_path());
  vindex::Matrix<std::uint64_t> m(2, 3);
  m.row(0)[0] = 1;
  m.row(0)[2] = 0x0102030405060708ULL;
  m.row(1)[1] = vindex::no_label;
  vindex::bench::write_npy_u64(m, path);

  std::ifstream in(path, std::ios::binary);
  const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  ASSERT_GE(bytes.size(), 10U);
  EXPECT_EQ(bytes.substr(0, 6), std::string("\x93NUMPY"));
  EXPECT_EQ(bytes[6], '\x01');
  EXPECT_EQ(bytes[7], '\x00');
  const std::size_t header_len =
      static_cast<unsigned char>(bytes[8]) +
      (static_cast<std::size_t>(static_cast<unsigned char>(bytes[9])) << 8U);
  const std::size_t data_at = 10 + header_len;
  EXPECT_EQ(data_at % 64, 0U);
  const std::string header = bytes.substr(10, header_len);
  EXPECT_NE(header.find("'descr': '<u8'"), std::string::npos) << header;
  EXPECT_NE(header.find("'shape': (2, 3)"), std::string::npos) << header;
  EXPECT_EQ(header.back(), '\n');
  ASSERT_EQ(bytes.size(), data_at + (std::size_t{6} * 8));
  const auto u64_at = [&](std::size_t i) {
    std::uint64_t v = 0;
    for (unsigned b = 0; b < 8; ++b) {
      v |= static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[data_at + (i * 8) + b]))
           << (8U * b);
    }
    return v;
  };
  EXPECT_EQ(u64_at(0), 1U);
  EXPECT_EQ(u64_at(2), 0x0102030405060708ULL);
  EXPECT_EQ(u64_at(4), vindex::no_label);
  fs::remove_all(path.parent_path());
}

// ---- run_hnsw on a tiny dataset ----

class BenchHnswRunTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = fs::temp_directory_path() / std::format("vindex-bench-hnsw-test-{}", ::getpid());
    fs::remove_all(dir_);
    std::mt19937 rng(11);  // NOLINT(cert-msc32-c,cert-msc51-cpp): fixed seed, reproducible test
    std::uniform_real_distribution<float> u(-1.0F, 1.0F);
    vindex::Matrix<float> base(300, 6);
    vindex::Matrix<float> queries(8, 6);
    for (float& v : base.data()) {
      v = u(rng);
    }
    for (float& v : queries.data()) {
      v = u(rng);
    }
    const auto gt = vindex::brute_force_knn(base, queries, 20, vindex::Metric::l2);
    const fs::path d = dir_ / "data" / "siftsmall";
    vindex::test::write_vecs(d / "siftsmall_base.fvecs", base);
    vindex::test::write_vecs(d / "siftsmall_query.fvecs", queries);
    vindex::test::write_vecs(d / "siftsmall_groundtruth.ivecs", gt.ids);
  }
  void TearDown() override { fs::remove_all(dir_); }

  [[nodiscard]] vindex::bench::BenchArgs args() const {
    data_dir_ = (dir_ / "data").string();
    ids_dir_ = (dir_ / "ids").string();
    return parse({"--dataset", "siftsmall", "--data-dir", data_dir_, "--algorithm", "hnsw", "--m",
                  "4", "--ef-construction", "20", "--ef-search", "10,300", "--runs", "2",
                  "--warmup", "1", "--ids-dir", ids_dir_});
  }
  [[nodiscard]] const fs::path& dir() const { return dir_; }

 private:
  fs::path dir_;
  mutable std::string data_dir_;
  mutable std::string ids_dir_;
};

TEST_F(BenchHnswRunTest, BuildThreadsReachTheBuildAndTheDocument) {
  auto a = args();
  a.build_threads = 3;
  const auto doc = vindex::bench::run_hnsw(a, vindex::bench::collect_env());
  EXPECT_EQ(doc["config"]["build_threads"], 3);
  EXPECT_EQ(doc["build_stats"]["size"], 300);
  a.variant.links = "nested";  // single-threaded store: refused, so the flag really got there
  EXPECT_THROW((void)vindex::bench::run_hnsw(a, vindex::bench::collect_env()),
               vindex::InvalidArgument);
}

TEST_F(BenchHnswRunTest, RunDocumentHasSchemaV2Fields) {
  auto env = vindex::bench::collect_env();
  env["pinning"] = "test";
  const auto doc = vindex::bench::run_hnsw(args(), env);
  EXPECT_EQ(doc["schema_version"], 2);
  EXPECT_EQ(doc["kind"], "run");
  EXPECT_EQ(doc["name"], "vindex-siftsmall-M4-efc20");
  EXPECT_EQ(doc["algorithm"], "hnsw");
  EXPECT_EQ(doc["distance_kernel"], vindex::distance::active_kernel());
  EXPECT_TRUE(doc["library"]["build"].is_null());
  EXPECT_TRUE(doc["library"]["build_flags"].is_string());
  EXPECT_EQ(doc["env"]["pinning"], "test");
  EXPECT_EQ(doc["config"]["M"], 4);
  EXPECT_EQ(doc["config"]["ef_construction"], 20);
  EXPECT_EQ(doc["config"]["seed"], 100);
  EXPECT_EQ(doc["config"]["build_threads"], 1);
  EXPECT_EQ(doc["config"]["threads"], 1);
  EXPECT_GT(doc["build_seconds"].get<double>(), 0.0);
  EXPECT_EQ(doc["build_stats"]["size"], 300);
  EXPECT_TRUE(doc["build_stats"]["parent_fallbacks"].is_number_unsigned());
  std::size_t total = 0;
  for (const auto& c : doc["build_stats"]["level_counts"]) {
    total += c.get<std::size_t>();
  }
  EXPECT_EQ(total, 300U);

  ASSERT_EQ(doc["points"].size(), 2U);
  for (const auto& p : doc["points"]) {
    EXPECT_TRUE(p["recall_at_k_tie_aware"].is_null());
    EXPECT_EQ(p["qps"]["samples"].size(), 2U);
    EXPECT_EQ(p["qps"]["earlier_samples"].size(), p["qps"]["reruns"].get<std::size_t>());
    EXPECT_TRUE(p["unstable"].is_boolean());
    EXPECT_EQ(p["latency_us"]["n"], 16);  // 8 queries x 2 runs
  }
  // ef = 300 >= size: the search is exhaustive, so recall is exact (M2 property).
  EXPECT_EQ(doc["points"][1]["params"]["ef_search"], 300);
  EXPECT_EQ(doc["points"][1]["recall_at_k"], 1.0);
}

TEST_F(BenchHnswRunTest, Int8RunSweepsEveryDepthOnTheSameGraph) {
  auto a = args();
  a.quant = "int8";
  a.rerank_k = {0, 300};
  a.out_dir = dir() / "results";
  const auto doc = vindex::bench::run_hnsw(a, vindex::bench::collect_env());
  EXPECT_EQ(doc["name"], "vindex-siftsmall-M4-efc20-int8");
  EXPECT_EQ(doc["config"]["quant"], "int8");
  EXPECT_EQ(doc["config"]["rerank_k"], (std::vector<std::size_t>{0, 300}));
  EXPECT_EQ(doc["dataset"]["n_base"], 300);
  EXPECT_EQ(doc["dataset"]["dims"], 6);
  EXPECT_GE(doc["quantize_seconds"].get<double>(), 0.0);
  EXPECT_TRUE(fs::is_empty(a.out_dir));  // the scratch file is unlinked

  const auto& f32 = doc["memory"]["f32"];
  const auto& int8 = doc["memory"]["int8"];
  EXPECT_EQ(f32["f32_heap_bytes"], 300 * 64);  // 6 dims pad to 64 B
  EXPECT_EQ(int8["f32_heap_bytes"], 0);
  EXPECT_EQ(int8["f32_file_bytes"], 300 * 64);
  EXPECT_EQ(int8["code_bytes"], 300 * 64);
  EXPECT_GT(int8["resident_bytes"].get<std::size_t>(), 0U);

  ASSERT_EQ(doc["points"].size(), 6U);  // 2 ef x (f32 + 2 depths)
  const auto& plain = doc["points"][1];
  EXPECT_EQ(plain["params"].size(), 1U);
  EXPECT_FALSE(plain["search_stats"].contains("rerank_distances"));
  const auto& full = doc["points"][5];
  EXPECT_EQ(full["params"]["ef_search"], 300);
  EXPECT_EQ(full["params"]["quant"], "int8");
  EXPECT_EQ(full["params"]["rerank_k"], 300);
  EXPECT_EQ(full["recall_at_k"], 1.0);  // everything re-ranked exactly
  EXPECT_EQ(full["search_stats"]["rerank_distances"], 300.0);
  EXPECT_TRUE(fs::exists(a.ids_dir.value_or(fs::path{}) / "ids_int8-rr300_ef10.npy"));

  const auto path = vindex::bench::default_output_path(a, vindex::bench::collect_env());
  EXPECT_TRUE(path.filename().string().starts_with("vindex-hnsw-siftsmall-M4-efc20-int8-")) << path;
}

TEST_F(BenchHnswRunTest, DefaultDocumentHasNoQuantizationKeys) {
  const auto doc = vindex::bench::run_hnsw(args(), vindex::bench::collect_env());
  EXPECT_FALSE(doc.contains("memory"));
  EXPECT_FALSE(doc.contains("quantize_seconds"));
  EXPECT_FALSE(doc["config"].contains("quant"));
  EXPECT_FALSE(doc["config"].contains("rerank_k"));
}

TEST_F(BenchHnswRunTest, SavedIndexesOpenWithTheSameRecall) {
  auto a = args();
  a.quant = "int8";
  a.rerank_k = {50};
  a.save_index = dir() / "saved";
  const auto env = vindex::bench::collect_env();
  const auto built = vindex::bench::run_hnsw(a, env);
  ASSERT_EQ(built["points"].size(), 4U);  // two ef values, f32 then int8
  for (const std::string file : {"f32", "int8"}) {
    const bool int8 = file == "int8";
    const fs::path path = dir() / "saved" / (file + ".vidx");
    EXPECT_EQ(built["saved"][file]["file_bytes"], fs::file_size(path));
    for (const std::string mode : {"load", "mmap"}) {
      auto b = args();
      b.open_index = path;
      b.open_mode = mode;
      if (int8) {
        b.rerank_k = {50};
      }
      const auto doc = vindex::bench::run_hnsw(b, env);
      EXPECT_EQ(doc["name"], "vindex-siftsmall-M4-efc20" + (int8 ? "-int8-" + mode : "-" + mode));
      EXPECT_TRUE(doc["build_seconds"].is_null());
      EXPECT_EQ(doc["config"]["M"], 4);
      EXPECT_EQ(doc["build_stats"], built["build_stats"]);
      const auto& open = doc["open"];
      EXPECT_EQ(open["mode"], mode);
      EXPECT_GT(open["seconds"].get<double>(), 0.0);
      EXPECT_GT(open["first_result_seconds"].get<double>(), open["seconds"].get<double>());
      EXPECT_EQ(open["first_queries"]["n"], 8);
      const bool in_file = int8 || mode == "mmap";
      EXPECT_EQ(open["memory"]["f32_heap_bytes"] == 0, in_file);
      EXPECT_EQ(open["memory"]["f32_file_bytes"] != 0, in_file);
      ASSERT_EQ(doc["points"].size(), 2U);
      for (std::size_t i = 0; i < 2; ++i) {
        EXPECT_EQ(doc["points"][i]["recall_at_k"],
                  built["points"][i + (int8 ? 2 : 0)]["recall_at_k"]);
      }
    }
  }
}

TEST_F(BenchHnswRunTest, OpenIndexRejectsWhatDoesNotFit) {
  auto a = args();
  const auto env = vindex::bench::collect_env();
  vindex::Index({.dims = 3, .capacity = 1}).save(dir() / "other.vidx");
  a.open_index = dir() / "other.vidx";
  EXPECT_THROW((void)vindex::bench::run_hnsw(a, env), vindex::InvalidArgument);  // dims
  vindex::Index({.dims = 6, .capacity = 1}).save(dir() / "f32.vidx");
  a.open_index = dir() / "f32.vidx";
  a.rerank_k = {50};
  EXPECT_THROW((void)vindex::bench::run_hnsw(a, env), vindex::InvalidArgument);  // not int8
  a.rerank_k = {0};
  EXPECT_THROW((void)vindex::bench::run_hnsw(a, env), vindex::InvalidArgument);  // 0 vectors
  a.open_index = dir() / "missing.vidx";
  EXPECT_THROW((void)vindex::bench::run_hnsw(a, env), vindex::IoError);
}

TEST_F(BenchHnswRunTest, WritesIdsPerEfMatchingTheReportedRecall) {
  const auto a = args();
  const auto doc = vindex::bench::run_hnsw(a, vindex::bench::collect_env());
  const fs::path ids = a.ids_dir.value_or(fs::path{});
  ASSERT_FALSE(ids.empty());
  for (const std::size_t ef : a.ef_search) {
    EXPECT_TRUE(fs::exists(ids / ("ids_ef" + std::to_string(ef) + ".npy"))) << ef;
  }
  // The npy content is checked against recall from Python (bench/tests/test_sweep.py).
}

TEST_F(BenchHnswRunTest, KWiderThanGroundTruthFailsBeforeTheBuild) {
  auto a = args();
  a.k = 21;  // the fixture's ground truth is 20 wide
  a.ef_search = {300};
  EXPECT_THROW((void)vindex::bench::run_hnsw(a, vindex::bench::collect_env()), InvalidArgument);
}

TEST_F(BenchHnswRunTest, DefaultOutputPathNamesTheBuild) {
  const auto a = args();
  const auto path = vindex::bench::default_output_path(a, vindex::bench::collect_env());
  EXPECT_TRUE(path.filename().string().starts_with("vindex-hnsw-siftsmall-M4-efc20-")) << path;
}

TEST(BenchEnv, ProcessMemoryIsReadable) {
  const auto memory = vindex::bench::process_memory();
  EXPECT_GT(memory.resident_bytes.value_or(0), 0U);
  EXPECT_GT(memory.anonymous_bytes.value_or(0), 0U);
}

TEST(BenchEnv, PinningIsDescribed) {
  const std::string p = vindex::bench::apply_qos_and_describe_pinning();
  EXPECT_FALSE(p.empty());
#ifdef __APPLE__
  EXPECT_TRUE(p.starts_with("none (macOS QoS")) << p;
#endif
}

// ---- M4: --variant ----

TEST(BenchVariant, DefaultsAndSuffixes) {
  using vindex::bench::parse_variant;
  using vindex::bench::Variant;
  EXPECT_EQ(parse({"--dataset", "s", "--algorithm", "hnsw"}).variant, Variant{});
  EXPECT_EQ(parse_variant("links=flat"), Variant{});
  EXPECT_EQ(Variant{}.suffix(), "");
  EXPECT_EQ(Variant{}.str(), "links=flat,visited=generation,prefetch=off");
  EXPECT_EQ(parse_variant("links=nested").suffix(), "-nested");
  EXPECT_EQ(parse_variant("visited=unordered").suffix(), "-unordered");
  EXPECT_EQ(parse_variant("visited=bitset,links=flat").suffix(), "-bitset");
  EXPECT_EQ(parse_variant("prefetch=next").suffix(), "-prefetch-next");
  EXPECT_EQ(parse_variant("prefetch=all,visited=generation").suffix(), "-prefetch-all");
  // Every supported variant round-trips through its own str().
  for (const Variant& v : vindex::bench::supported_variants()) {
    EXPECT_EQ(parse_variant(v.str()), v) << v.str();
  }
  EXPECT_EQ(vindex::bench::supported_variants().front(), Variant{});
  EXPECT_EQ(
      parse({"--dataset", "s", "--algorithm", "hnsw", "--variant", "links=nested"}).variant.links,
      "nested");
}

TEST(BenchVariant, Rejects) {
  using vindex::bench::parse_variant;
  for (const char* bad : {"", "links", "links=", "=flat", "links=flat,", "links=flat,links=flat",
                          "links=tree", "visited=hash", "prefetch=on", "colour=red"}) {
    EXPECT_THROW((void)parse_variant(bad), InvalidArgument) << bad;
  }
  // A combination that changes two things is not built; the message lists what is.
  try {
    (void)parse_variant("links=nested,visited=bitset");
    ADD_FAILURE() << "expected InvalidArgument";
  } catch (const InvalidArgument& e) {
    EXPECT_NE(std::string(e.what()).find("prefetch=all"), std::string::npos) << e.what();
  }
  // Brute force has no graph to vary.
  EXPECT_THROW((void)parse({"--dataset", "s", "--variant", "links=nested"}), InvalidArgument);
}

TEST_F(BenchHnswRunTest, RunDocumentHasM4Fields) {
  const auto doc = vindex::bench::run_hnsw(args(), vindex::bench::collect_env());
  EXPECT_EQ(doc["variant"]["links"], "flat");
  EXPECT_EQ(doc["variant"]["visited"], "generation");
  EXPECT_EQ(doc["variant"]["prefetch"], "off");
  EXPECT_GT(doc["links_bytes"].get<std::size_t>(), 300U * 4U);  // >= one word per node
  EXPECT_GT(doc["peak_rss_bytes"].get<std::size_t>(), 0U);
  for (const auto& p : doc["points"]) {
    const auto& st = p["search_stats"];
    EXPECT_GT(st["distance_computations"].get<double>(), 0.0);
    EXPECT_GE(st["distance_computations"].get<double>(), st["visited"].get<double>());
    EXPECT_GE(st["visited"].get<double>(), 10.0);  // k = 10 results were all visited
    double sum = 0.0;
    for (const auto& h : st["hops_per_layer"]) {
      sum += h.get<double>();
    }
    EXPECT_NEAR(sum, st["hops"].get<double>(), 1e-9);
    EXPECT_EQ(st["hops_per_layer"].size(), doc["build_stats"]["top_level"].get<std::size_t>() + 1);
  }
  // ef = 300 >= size: every node is visited exactly once.
  EXPECT_EQ(doc["points"][1]["search_stats"]["visited"], 300.0);
}

TEST_F(BenchHnswRunTest, EveryVariantReturnsTheSameIds) {
  // ADR 0001 through the bench tool: same ids per ef, same recall and counters; names differ.
  const auto ref_args = args();
  const auto ref = vindex::bench::run_hnsw(ref_args, vindex::bench::collect_env());
  const auto read = [](const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  const fs::path ids_dir = ref_args.ids_dir.value_or(fs::path{});
  ASSERT_FALSE(ids_dir.empty());
  std::vector<std::string> ref_ids;
  ref_ids.reserve(ref_args.ef_search.size());
  for (const std::size_t ef : ref_args.ef_search) {
    ref_ids.push_back(read(ids_dir / std::format("ids_ef{}.npy", ef)));
  }
  for (const auto& v : vindex::bench::supported_variants()) {
    auto a = args();
    a.variant = v;
    const auto doc = vindex::bench::run_hnsw(a, vindex::bench::collect_env());
    EXPECT_EQ(doc["name"], "vindex-siftsmall-M4-efc20" + v.suffix());
    EXPECT_EQ(doc["variant"]["links"], v.links);
    for (std::size_t i = 0; i < a.ef_search.size(); ++i) {
      EXPECT_EQ(read(ids_dir / std::format("ids_ef{}.npy", a.ef_search[i])), ref_ids[i])
          << v.str() << " ef " << a.ef_search[i];
      EXPECT_EQ(doc["points"][i]["recall_at_k"], ref["points"][i]["recall_at_k"]) << v.str();
      EXPECT_EQ(doc["points"][i]["search_stats"], ref["points"][i]["search_stats"]) << v.str();
    }
  }
  auto bad = args();
  bad.variant.links = "nested";
  bad.variant.visited = "bitset";  // not built: run_hnsw refuses instead of guessing
  EXPECT_THROW((void)vindex::bench::run_hnsw(bad, vindex::bench::collect_env()), InvalidArgument);
}

// ---- siftsmall: the bench tool reports exactly what the index gives ----

TEST(BenchHnswSiftsmall, RecallMatchesTheIndexDirectly) {
#ifndef NDEBUG
  GTEST_SKIP() << "unoptimised build (siftsmall build is ~66 s under ASan); runs in release/tsan";
#endif
  const fs::path dir = vindex::test::data_dir() / "siftsmall";
  for (const char* file :
       {"siftsmall_base.fvecs", "siftsmall_query.fvecs", "siftsmall_groundtruth.ivecs"}) {
    if (const auto why = vindex::test::missing_data(dir / file)) {
      GTEST_SKIP() << *why;
    }
  }
  const std::string data_dir = vindex::test::data_dir().string();
  const auto a = parse({"--dataset", "siftsmall", "--data-dir", data_dir, "--algorithm", "hnsw",
                        "--ef-search", "16", "--runs", "1", "--warmup", "0"});
  const auto doc = vindex::bench::run_hnsw(a, vindex::bench::collect_env());

  const auto base = vindex::load_fvecs(dir / "siftsmall_base.fvecs", 128);
  const auto queries = vindex::load_fvecs(dir / "siftsmall_query.fvecs", 128);
  const auto gt = vindex::load_ivecs(dir / "siftsmall_groundtruth.ivecs");
  vindex::Index index(vindex::IndexParams{
      .dims = 128, .m = 16, .ef_construction = 200, .capacity = base.rows(), .seed = 100});
  index.add_batch(base);
  const auto r = index.search(queries, 10, 16);
  vindex::Matrix<std::uint32_t> ids(queries.rows(), 10);
  for (std::size_t q = 0; q < queries.rows(); ++q) {
    for (std::size_t c = 0; c < 10; ++c) {
      ids.row(q)[c] = static_cast<std::uint32_t>(r.labels.row(q)[c]);
    }
  }
  EXPECT_EQ(doc["points"][0]["recall_at_k"].get<double>(), vindex::recall_at_k(ids, gt, 10));
  EXPECT_NEAR(doc["points"][0]["recall_at_k"].get<double>(), 0.969, 1e-12);  // M2 test value
  EXPECT_EQ(doc["build_stats"]["parent_fallbacks"], 0);
}

}  // namespace
