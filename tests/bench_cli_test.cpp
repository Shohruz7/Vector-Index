// vindex-bench: argument parsing, dataset resolution and the results document.
#include <gtest/gtest.h>
#include <unistd.h>  // getpid: ctest may run tests in parallel

#include <filesystem>
#include <format>
#include <fstream>
#include <nlohmann/json.hpp>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "bench_args.hpp"
#include "bench_env.hpp"
#include "bench_run.hpp"
#include "vecs_writer.hpp"
#include "vindex/brute_force.hpp"
#include "vindex/error.hpp"

namespace {

namespace fs = std::filesystem;
using vindex::InvalidArgument;
using vindex::bench::parse_args;

vindex::bench::BenchArgs parse(std::vector<std::string_view> args) { return parse_args(args); }

TEST(BenchArgs, Defaults) {
  const auto a = parse({"--dataset", "siftsmall"});
  EXPECT_EQ(a.dataset, "siftsmall");
  EXPECT_EQ(a.k, 10U);
  EXPECT_EQ(a.threads, 1U);
  EXPECT_EQ(a.runs, 3U);
  EXPECT_EQ(a.warmup, 1U);
  EXPECT_FALSE(a.max_queries.has_value());
  EXPECT_FALSE(a.out.has_value());
}

TEST(BenchArgs, AllFlags) {
  const auto a =
      parse({"--dataset", "sift1m", "--data-dir", "/d", "--k", "100", "--threads", "8", "--runs",
             "5", "--warmup", "0", "--max-queries", "1000", "--out", "x.json", "--out-dir", "o"});
  EXPECT_EQ(a.data_dir, fs::path("/d"));
  EXPECT_EQ(a.k, 100U);
  EXPECT_EQ(a.threads, 8U);
  EXPECT_EQ(a.runs, 5U);
  EXPECT_EQ(a.warmup, 0U);
  EXPECT_EQ(a.max_queries, 1000U);
  EXPECT_EQ(a.out, fs::path("x.json"));
  EXPECT_EQ(a.out_dir, fs::path("o"));
}

TEST(BenchArgs, Help) { EXPECT_TRUE(parse({"--help"}).help); }

TEST(BenchArgs, Rejects) {
  EXPECT_THROW((void)parse({}), InvalidArgument);  // --dataset required
  EXPECT_THROW((void)parse({"--dataset", "s", "--threads", "0"}), InvalidArgument);
  EXPECT_THROW((void)parse({"--dataset", "s", "--k", "0"}), InvalidArgument);
  EXPECT_THROW((void)parse({"--dataset", "s", "--runs", "0"}), InvalidArgument);
  EXPECT_THROW((void)parse({"--dataset", "s", "--threads", "-1"}), InvalidArgument);
  EXPECT_THROW((void)parse({"--dataset", "s", "--threads", "4x"}), InvalidArgument);
  EXPECT_THROW((void)parse({"--dataset", "s", "--threads", ""}), InvalidArgument);
  EXPECT_THROW((void)parse({"--dataset", "s", "--bogus", "1"}), InvalidArgument);
  EXPECT_THROW((void)parse({"--dataset"}), InvalidArgument);  // missing value
  EXPECT_THROW((void)parse({"--dataset", "s", "--threads", "1025"}), InvalidArgument);
}

TEST(BenchArgs, ThreadsZeroMessageNamesFlag) {
  try {
    (void)parse({"--dataset", "s", "--threads", "0"});
    FAIL();
  } catch (const InvalidArgument& e) {
    EXPECT_NE(std::string(e.what()).find("--threads"), std::string::npos) << e.what();
  }
}

TEST(BenchRun, UnknownDataset) {
  EXPECT_THROW((void)vindex::bench::resolve_dataset("mnist", "data"), InvalidArgument);
}

TEST(BenchEnv, HasEveryField) {
  const auto env = vindex::bench::collect_env();
  for (const char* key : {"git_commit", "git_dirty", "cpu_model", "arch", "os", "compiler",
                          "build_type", "hardware_threads", "library_version", "timestamp_utc"}) {
    EXPECT_TRUE(env.contains(key)) << key;
  }
  EXPECT_EQ(env["timestamp_utc"].get<std::string>().size(), 20U);  // 2026-12-08T21:00:00Z
}

class BenchRunTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = fs::temp_directory_path() / std::format("vindex-bench-cli-test-{}", ::getpid());
    fs::remove_all(dir_);
    // A tiny "siftsmall" with ground truth computed by brute force.
    std::mt19937 rng(7);  // NOLINT(cert-msc32-c,cert-msc51-cpp): fixed seed, reproducible test
    std::uniform_real_distribution<float> u(-1.0F, 1.0F);
    vindex::Matrix<float> base(60, 4);
    vindex::Matrix<float> queries(6, 4);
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

  [[nodiscard]] vindex::bench::BenchArgs args(std::string_view threads) const {
    data_dir_ = (dir_ / "data").string();
    out_dir_ = (dir_ / "results").string();
    return parse({"--dataset", "siftsmall", "--data-dir", data_dir_, "--threads", threads, "--runs",
                  "2", "--warmup", "1", "--out-dir", out_dir_});
  }
  [[nodiscard]] const fs::path& dir() const { return dir_; }

 private:
  fs::path dir_;
  mutable std::string data_dir_;
  mutable std::string out_dir_;
};

TEST_F(BenchRunTest, SingleThreadDocumentHasSchemaFields) {
  const auto env = vindex::bench::collect_env();
  const auto doc = vindex::bench::run_bruteforce(args("1"), env);
  EXPECT_EQ(doc["schema_version"], 1);
  EXPECT_EQ(doc["algorithm"], "bruteforce");
  EXPECT_EQ(doc["library"]["name"], "vindex");
  EXPECT_EQ(doc["dataset"]["n_base"], 60);
  EXPECT_EQ(doc["dataset"]["n_queries"], 6);
  EXPECT_EQ(doc["dataset"]["dims"], 4);
  EXPECT_EQ(doc["dataset"]["metric"], "l2");
  EXPECT_EQ(doc["env"], env);
  EXPECT_EQ(doc["config"]["k"], 10);
  EXPECT_EQ(doc["config"]["threads"], 1);
  EXPECT_EQ(doc["config"]["timing"], "batch QPS; per-query latency");
  ASSERT_EQ(doc["points"].size(), 1U);
  const auto& p = doc["points"][0];
  EXPECT_EQ(p["recall_at_k"], 1.0);
  EXPECT_EQ(p["qps"]["samples"].size(), 2U);
  EXPECT_GT(p["qps"]["median"].get<double>(), 0.0);
  ASSERT_FALSE(p["latency_us"].is_null());
  EXPECT_EQ(p["latency_us"]["n"], 12);  // 6 queries x 2 runs
  EXPECT_LE(p["latency_us"]["p50"].get<double>(), p["latency_us"]["p99"].get<double>());
}

TEST_F(BenchRunTest, MultiThreadIsBatchTimedWithSameRecall) {
  const auto doc = vindex::bench::run_bruteforce(args("3"), vindex::bench::collect_env());
  EXPECT_EQ(doc["config"]["timing"], "batch QPS");
  EXPECT_TRUE(doc["points"][0]["latency_us"].is_null());
  EXPECT_EQ(doc["points"][0]["recall_at_k"], 1.0);
}

TEST_F(BenchRunTest, MaxQueriesTruncates) {
  auto a = args("1");
  a.max_queries = 2;
  const auto doc = vindex::bench::run_bruteforce(a, vindex::bench::collect_env());
  EXPECT_EQ(doc["dataset"]["n_queries"], 2);
  EXPECT_EQ(doc["config"]["max_queries"], 2);
}

TEST_F(BenchRunTest, KWiderThanGroundTruthFailsUpFront) {
  auto a = args("1");
  a.k = 21;  // the fixture's ground truth is 20 wide
  EXPECT_THROW((void)vindex::bench::run_bruteforce(a, vindex::bench::collect_env()),
               InvalidArgument);
}

TEST_F(BenchRunTest, MissingDataIsIoError) {
  auto a = args("1");
  a.data_dir = dir() / "nowhere";
  EXPECT_THROW((void)vindex::bench::run_bruteforce(a, vindex::bench::collect_env()),
               vindex::IoError);
}

TEST_F(BenchRunTest, WriteNeverOverwrites) {
  const auto a = args("1");
  const auto env = vindex::bench::collect_env();
  const auto path = vindex::bench::default_output_path(a, env);
  EXPECT_EQ(path.parent_path(), dir() / "results");
  EXPECT_TRUE(path.filename().string().starts_with("bruteforce-siftsmall-t1-"));
  const nlohmann::json doc = {{"x", 1}};
  const auto first = vindex::bench::write_results(doc, path);
  const auto second = vindex::bench::write_results(doc, path);
  EXPECT_EQ(first, path);
  EXPECT_NE(second, first);
  EXPECT_TRUE(second.filename().string().ends_with("-r2.json"));
  std::ifstream in(first);
  EXPECT_EQ(nlohmann::json::parse(in), doc);
}

}  // namespace
