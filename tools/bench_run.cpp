#include "bench_run.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <fstream>
#include <vector>

#include "distance/distance.hpp"
#include "vindex/brute_force.hpp"
#include "vindex/data.hpp"
#include "vindex/error.hpp"
#include "vindex/recall.hpp"

namespace vindex::bench {

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

template <class T>
Matrix<T> head(const Matrix<T>& m, std::size_t n) {
  Matrix<T> out(std::min(n, m.rows()), m.dims());
  for (std::size_t i = 0; i < out.rows(); ++i) {
    std::ranges::copy(m.row(i), out.row(i).begin());
  }
  return out;
}

double seconds_since(Clock::time_point start) {
  return std::chrono::duration<double>(Clock::now() - start).count();
}

// Nearest-rank percentile of an ascending-sorted sample.
double percentile(const std::vector<double>& sorted, double p) {
  const auto rank =
      static_cast<std::size_t>(std::ceil(p / 100.0 * static_cast<double>(sorted.size())));
  return sorted[std::clamp<std::size_t>(rank, 1, sorted.size()) - 1];
}

double median(std::vector<double> v) {
  std::ranges::sort(v);
  const std::size_t n = v.size();
  return n % 2 == 1 ? v[n / 2] : (v[(n / 2) - 1] + v[n / 2]) / 2.0;
}

// One batch pass over all queries: its time gives QPS (same method as bench/run_hnswlib.py).
struct BatchPass {
  double seconds = 0.0;
  Matrix<std::uint32_t> ids;
};

BatchPass batch_pass(const Matrix<float>& base, const Matrix<float>& queries, std::size_t k,
                     Metric metric, std::size_t threads) {
  const auto start = Clock::now();
  KnnResult r = brute_force_knn(base, queries, k, metric, threads);
  return {.seconds = seconds_since(start), .ids = std::move(r.ids)};
}

// A separate single-threaded pass timing each query on its own (for p50/p99). Kept out of the
// QPS pass so per-query timer and setup overhead never inflates QPS.
std::vector<double> latency_pass(const Matrix<float>& base, const Matrix<float>& queries,
                                 std::size_t k, Metric metric) {
  std::vector<double> latencies_us;
  latencies_us.reserve(queries.rows());
  Matrix<float> one(1, queries.dims());
  for (std::size_t q = 0; q < queries.rows(); ++q) {
    std::ranges::copy(queries.row(q), one.row(0).begin());
    const auto t0 = Clock::now();
    (void)brute_force_knn(base, one, k, metric, 1);
    latencies_us.push_back(seconds_since(t0) * 1e6);
  }
  return latencies_us;
}

}  // namespace

DatasetFiles resolve_dataset(const std::string& name, const fs::path& data_dir) {
  // TEXMEX layout produced by scripts/fetch_data.sh: data/<name>/<prefix>_{base,query}.fvecs.
  const auto texmex = [&](const std::string& prefix) {
    const fs::path d = data_dir / name;
    return DatasetFiles{.name = name,
                        .base = d / (prefix + "_base.fvecs"),
                        .query = d / (prefix + "_query.fvecs"),
                        .groundtruth = d / (prefix + "_groundtruth.ivecs"),
                        .metric = Metric::l2,
                        .hdf5 = false};
  };
  if (name == "siftsmall") {
    return texmex("siftsmall");
  }
  if (name == "sift1m") {
    return texmex("sift");
  }
  if (name == "glove100") {
    const fs::path f = data_dir / "glove100" / "glove-100-angular.hdf5";
    return {.name = name,
            .base = f,
            .query = f,
            .groundtruth = f,
            .metric = Metric::cosine,
            .hdf5 = true};
  }
  throw InvalidArgument(
      std::format("unknown dataset '{}' (expected siftsmall, sift1m or glove100)", name));
}

nlohmann::json run_bruteforce(const BenchArgs& args, const nlohmann::json& env) {
  const DatasetFiles files = resolve_dataset(args.dataset, args.data_dir);
  if (files.hdf5) {
    (void)load_hdf5_f32(files.base, "train");  // throws a clear error until the reader exists
  }
  const Matrix<float> base = load_fvecs(files.base);
  Matrix<float> queries = load_fvecs(files.query, base.dims());
  Matrix<std::uint32_t> gt = load_ivecs(files.groundtruth);
  if (gt.rows() != queries.rows()) {
    throw FormatError(std::format("{}: {} rows but the query file has {}",
                                  files.groundtruth.string(), gt.rows(), queries.rows()));
  }
  if (args.k > gt.dims()) {  // fail before any (possibly minutes-long) pass
    throw InvalidArgument(std::format("--k {} exceeds the ground-truth width {} of {}", args.k,
                                      gt.dims(), files.groundtruth.string()));
  }
  if (args.max_queries && *args.max_queries < queries.rows()) {
    queries = head(queries, *args.max_queries);
    gt = head(gt, *args.max_queries);
  }

  // Cosine would make brute_force_knn re-normalise the base on every single-query call, so
  // normalise once here and rank by inner product (same order; distances shift by a constant 1).
  Metric metric = files.metric;
  Matrix<float> base_n;
  if (metric == Metric::cosine) {
    base_n = base.clone();
    for (std::size_t i = 0; i < base_n.rows(); ++i) {
      distance::normalize(base_n.row(i));
    }
    for (std::size_t i = 0; i < queries.rows(); ++i) {
      distance::normalize(queries.row(i));
    }
    metric = Metric::inner_product;
  }
  const Matrix<float>& b = files.metric == Metric::cosine ? base_n : base;

  for (std::size_t w = 0; w < args.warmup; ++w) {
    (void)batch_pass(b, queries, args.k, metric, args.threads);
  }
  std::vector<double> qps;
  std::vector<double> latencies;
  double recall = -1.0;
  for (std::size_t r = 0; r < args.runs; ++r) {
    const BatchPass pass = batch_pass(b, queries, args.k, metric, args.threads);
    qps.push_back(static_cast<double>(queries.rows()) / pass.seconds);
    const double this_recall = recall_at_k(pass.ids, gt, args.k);
    if (recall >= 0.0 && this_recall != recall) {
      throw Error("brute force is not deterministic across runs (recall changed)");
    }
    recall = this_recall;
    if (args.threads == 1) {
      const std::vector<double> l = latency_pass(b, queries, args.k, metric);
      latencies.insert(latencies.end(), l.begin(), l.end());
    }
  }

  nlohmann::json latency = nullptr;
  if (!latencies.empty()) {
    std::ranges::sort(latencies);
    latency = {{"p50", percentile(latencies, 50)},
               {"p99", percentile(latencies, 99)},
               {"n", latencies.size()},
               {"pooled_over_runs", args.runs}};
  }

  return {
      {"schema_version", schema_version},
      {"name", std::format("bruteforce-{}-t{}", files.name, args.threads)},
      {"library", {{"name", "vindex"}, {"version", env.value("library_version", "unknown")}}},
      {"algorithm", "bruteforce"},
      {"dataset",
       {{"name", files.name},
        {"n_base", base.rows()},
        {"n_queries", queries.rows()},
        {"dims", base.dims()},
        {"metric", to_string(files.metric)}}},
      {"env", env},
      {"config",
       {{"k", args.k},
        {"threads", args.threads},
        {"runs", args.runs},
        {"warmup", args.warmup},
        {"max_queries", args.max_queries ? nlohmann::json(*args.max_queries) : nullptr},
        {"timing", args.threads == 1 ? "batch QPS; per-query latency" : "batch QPS"}}},
      {"build_seconds", nullptr},
      {"points",
       {{{"params", nlohmann::json::object()},
         {"recall_at_k", recall},
         {"qps", {{"median", median(qps)}, {"samples", qps}}},
         {"latency_us", latency}}}},
  };
}

fs::path default_output_path(const BenchArgs& args, const nlohmann::json& env) {
  const std::string commit = env.value("git_commit", "unknown");
  const std::string sha = commit.size() >= 7 ? commit.substr(0, 7) : "unknown";
  std::string date = env.value("timestamp_utc", "unknown");  // 2026-12-08T21:00:00Z
  std::erase(date, '-');
  date = date.substr(0, 8);
  return args.out_dir /
         std::format("bruteforce-{}-t{}-{}-{}.json", args.dataset, args.threads, date, sha);
}

fs::path write_results(const nlohmann::json& doc, const fs::path& path) {
  fs::path target = path;
  for (int n = 2; fs::exists(target); ++n) {
    target = path.parent_path() /
             std::format("{}-r{}{}", path.stem().string(), n, path.extension().string());
  }
  std::error_code ec;
  if (target.has_parent_path()) {
    fs::create_directories(target.parent_path(), ec);
    if (ec) {
      throw IoError(std::format("{}: cannot create directory: {}", target.parent_path().string(),
                                ec.message()));
    }
  }
  std::ofstream out(target);
  out << doc.dump(2) << '\n';
  out.close();
  if (!out) {
    throw IoError(std::format("{}: write failed", target.string()));
  }
  return target;
}

}  // namespace vindex::bench
