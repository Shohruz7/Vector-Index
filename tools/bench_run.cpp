#include "bench_run.hpp"

#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bench_env.hpp"
#include "distance/distance.hpp"
#include "index_core.hpp"
#include "persist/index_file.hpp"
#include "vindex/brute_force.hpp"
#include "vindex/data.hpp"
#include "vindex/error.hpp"
#include "vindex/index.hpp"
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

// QPS spread of one attempt: (max - min) / median.
double spread_of(const std::vector<double>& samples, double med) {
  const auto [lo, hi] = std::ranges::minmax(samples);
  return (hi - lo) / med;
}

// Search labels -> row ids for recall_at_k. Labels are row ids (add_batch); padding (no_label)
// becomes UINT32_MAX, which never matches a ground-truth id.
Matrix<std::uint32_t> to_ids(const Matrix<std::uint64_t>& labels) {
  Matrix<std::uint32_t> ids(labels.rows(), labels.dims());
  for (std::size_t q = 0; q < labels.rows(); ++q) {
    for (std::size_t c = 0; c < labels.dims(); ++c) {
      const std::uint64_t l = labels.row(q)[c];
      ids.row(q)[c] = l == no_label ? UINT32_MAX : static_cast<std::uint32_t>(l);
    }
  }
  return ids;
}

std::string build_flags() {
#ifdef VINDEX_BUILD_FLAGS
  return VINDEX_BUILD_FLAGS;
#else
  return "unknown";
#endif
}

// Peak resident set size of this process so far (getrusage: bytes on macOS, KiB on Linux);
// null when getrusage fails, so a failure is never recorded as a size.
nlohmann::json peak_rss_bytes() {
  rusage ru{};
  if (getrusage(RUSAGE_SELF, &ru) != 0) {
    return nullptr;
  }
  // glibc declares rusage's fields inside anonymous unions; ru_maxrss is still the documented
  // way to read peak RSS (macOS declares a plain field, so this only fires on Linux).
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
  const auto max_rss = static_cast<std::size_t>(ru.ru_maxrss);
#ifdef __APPLE__
  return max_rss;
#else
  return max_rss * 1024;
#endif
}

struct PageIns {
  std::int64_t major_faults = 0;  // pages the process had to wait for, from a file or swap
  std::int64_t blocks_read = 0;   // block input operations charged to the process
};

// So far, for this process; {} if getrusage fails.
PageIns page_ins() {
  rusage ru{};
  if (getrusage(RUSAGE_SELF, &ru) != 0) {
    return {};
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access): as in peak_rss_bytes
  return {.major_faults = ru.ru_majflt, .blocks_read = ru.ru_inblock};
}

nlohmann::json since(const PageIns& before) {
  const PageIns now = page_ins();
  return {{"major_faults", now.major_faults - before.major_faults},
          {"blocks_read", now.blocks_read - before.blocks_read}};
}

// Mean per-query work at one ef, from search_with_stats over every query (an untimed pass).
template <class Core>
nlohmann::json mean_search_stats(const Core& index, const Matrix<float>& queries, std::size_t k,
                                 std::size_t ef, std::size_t rerank_k) {
  double distances = 0.0;
  double visited = 0.0;
  double hops = 0.0;
  double reranked = 0.0;
  std::vector<double> per_layer;
  for (std::size_t q = 0; q < queries.rows(); ++q) {
    const SearchWithStats r = index.search_with_stats(queries.row(q), k, ef, rerank_k);
    reranked += static_cast<double>(r.stats.rerank_distances);
    distances += static_cast<double>(r.stats.distance_computations);
    visited += static_cast<double>(r.stats.visited);
    per_layer.resize(std::max(per_layer.size(), r.stats.hops_per_layer.size()), 0.0);
    for (std::size_t l = 0; l < r.stats.hops_per_layer.size(); ++l) {
      per_layer[l] += static_cast<double>(r.stats.hops_per_layer[l]);
      hops += static_cast<double>(r.stats.hops_per_layer[l]);
    }
  }
  const auto n = static_cast<double>(queries.rows());
  for (double& h : per_layer) {
    h /= n;
  }
  nlohmann::json out = {{"distance_computations", distances / n},
                        {"visited", visited / n},
                        {"hops", hops / n},
                        {"hops_per_layer", per_layer}};
  if (index.quantized()) {  // absent from f32 documents, which keep their keys
    out["rerank_distances"] = reranked / n;
  }
  return out;
}

}  // namespace

QpsResult measure_qps(const std::function<double()>& pass, std::size_t n_queries,
                      const QpsSampling& sampling) {
  if (sampling.runs == 0 || n_queries == 0) {
    throw InvalidArgument("measure_qps: runs and n_queries must be >= 1");
  }
  QpsResult out;
  for (std::size_t attempt = 0;; ++attempt) {
    std::vector<double> samples;
    samples.reserve(sampling.runs);
    for (std::size_t r = 0; r < sampling.runs; ++r) {
      double seconds = pass();
      std::size_t passes = 1;
      while (seconds < sampling.min_sample_seconds) {
        seconds += pass();
        ++passes;
      }
      samples.push_back(static_cast<double>(passes * n_queries) / seconds);
    }
    const double med = median(samples);
    const double spread = spread_of(samples, med);
    if (spread <= sampling.spread_threshold || attempt == sampling.max_reruns) {
      out.median = med;
      out.spread = spread;
      out.samples = std::move(samples);
      out.reruns = attempt;
      out.unstable = spread > sampling.spread_threshold;
      return out;
    }
    out.earlier_samples.push_back(std::move(samples));
  }
}

void write_npy_u64(const Matrix<std::uint64_t>& m, const fs::path& path) {
  // NPY 1.0: magic, version, little-endian u16 header length, then a Python-dict header padded
  // with spaces and ended by '\n' so the data starts at a multiple of 64 bytes.
  std::string header = std::format(
      "{{'descr': '<u8', 'fortran_order': False, 'shape': ({}, {}), }}", m.rows(), m.dims());
  constexpr std::size_t preamble = 10;  // magic (6) + version (2) + header length (2)
  const std::size_t total = ((preamble + header.size() + 1 + 63) / 64) * 64;
  header.append(total - preamble - header.size() - 1, ' ');
  header.push_back('\n');
  std::string bytes = "\x93NUMPY";
  bytes.push_back('\x01');
  bytes.push_back('\x00');
  bytes.push_back(static_cast<char>(header.size() & 0xFFU));
  bytes.push_back(static_cast<char>((header.size() >> 8U) & 0xFFU));
  bytes += header;
  bytes.reserve(bytes.size() + (m.rows() * m.dims() * 8));
  for (std::size_t r = 0; r < m.rows(); ++r) {
    for (const std::uint64_t v : m.row(r)) {
      for (unsigned b = 0; b < 8; ++b) {  // explicit little-endian, independent of the host
        bytes.push_back(static_cast<char>((v >> (8U * b)) & 0xFFU));
      }
    }
  }
  if (path.has_parent_path()) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) {
      throw IoError(std::format("{}: cannot create directory: {}", path.parent_path().string(),
                                ec.message()));
    }
  }
  std::ofstream out(path, std::ios::binary);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  out.close();
  if (!out) {
    throw IoError(std::format("{}: write failed", path.string()));
  }
}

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

namespace {

std::string quant_suffix(const BenchArgs& args) { return args.quant == "int8" ? "-int8" : ""; }

nlohmann::json optional_json(const std::optional<std::size_t>& value) {
  return value ? nlohmann::json(*value) : nlohmann::json(nullptr);
}

// The index's components plus what the whole process holds right now.
template <class Core>
nlohmann::json memory_json(const Core& index) {
  const IndexMemory m = index.memory();
  const ProcessMemory p = process_memory();
  return {{"f32_heap_bytes", m.f32_heap_bytes},
          {"f32_file_bytes", m.f32_file_bytes},
          {"code_bytes", m.code_bytes},
          {"link_bytes", m.link_bytes},
          {"resident_bytes", optional_json(p.resident_bytes)},
          {"anonymous_bytes", optional_json(p.anonymous_bytes)},
          {"file_backed_bytes", optional_json(p.file_backed_bytes)},
          {"footprint_bytes", optional_json(p.footprint_bytes)}};
}

// Measures every ef and appends one point each. `depth` is empty for the f32 sweep, else the
// re-rank depth of a sweep over a quantized index.
template <class Core>
void sweep_points(const Core& index, const BenchArgs& args, const Matrix<float>& queries,
                  const Matrix<std::uint32_t>& gt, std::optional<std::size_t> depth,
                  nlohmann::json& points) {
  const std::size_t rerank_k = depth.value_or(0);
  const QpsSampling sampling{.runs = args.runs,
                             .min_sample_seconds = args.min_sample_seconds,
                             .spread_threshold = args.spread_threshold,
                             .max_reruns = args.max_reruns};
  for (const std::size_t ef : args.ef_search) {
    for (std::size_t w = 0; w < args.warmup; ++w) {
      (void)index.search(queries, args.k, ef, rerank_k);
    }
    SearchResult last;
    const QpsResult qps = measure_qps(
        [&] {
          const auto t0 = Clock::now();
          last = index.search(queries, args.k, ef, rerank_k);
          return seconds_since(t0);
        },
        queries.rows(), sampling);
    const double recall = recall_at_k(to_ids(last.labels), gt, args.k);

    // Per-query latency: one pass per measured sample, as in M1 (pooled, nearest rank).
    std::vector<double> latencies;
    latencies.reserve(queries.rows() * args.runs);
    for (std::size_t r = 0; r < args.runs; ++r) {
      for (std::size_t q = 0; q < queries.rows(); ++q) {
        const auto t0 = Clock::now();
        (void)index.search(queries.row(q), args.k, ef, rerank_k);
        latencies.push_back(seconds_since(t0) * 1e6);
      }
    }
    std::ranges::sort(latencies);

    if (args.ids_dir) {
      const std::string prefix = depth ? std::format("int8-rr{}_", rerank_k) : "";
      write_npy_u64(last.labels, *args.ids_dir / std::format("ids_{}ef{}.npy", prefix, ef));
    }
    // Untimed: what each search did (distances, visited nodes, hops), to explain the QPS.
    nlohmann::json search_stats = mean_search_stats(index, queries, args.k, ef, rerank_k);
    nlohmann::json params = {{"ef_search", ef}};
    if (depth) {
      params["quant"] = "int8";
      params["rerank_k"] = rerank_k;
    }
    points.push_back({
        {"params", std::move(params)},
        {"recall_at_k", recall},
        {"recall_at_k_tie_aware", nullptr},
        {"unstable", qps.unstable},
        {"qps",
         {{"median", qps.median},
          {"samples", qps.samples},
          {"spread", qps.spread},
          {"reruns", qps.reruns},
          {"earlier_samples", qps.earlier_samples}}},
        {"latency_us",
         {{"p50", percentile(latencies, 50)},
          {"p99", percentile(latencies, 99)},
          {"n", latencies.size()},
          {"pooled_over_runs", args.runs}}},
        {"search_stats", std::move(search_stats)},
    });
  }
}

struct Queries {
  Matrix<float> vectors;
  Matrix<std::uint32_t> groundtruth;
};

// Fails before the (possibly long) build if they don't fit together.
Queries load_queries(const DatasetFiles& files, std::optional<std::size_t> dims,
                     const BenchArgs& args) {
  Queries q{.vectors = load_fvecs(files.query, dims), .groundtruth = load_ivecs(files.groundtruth)};
  if (q.groundtruth.rows() != q.vectors.rows()) {
    throw FormatError(std::format("{}: {} rows but the query file has {}",
                                  files.groundtruth.string(), q.groundtruth.rows(),
                                  q.vectors.rows()));
  }
  if (args.k > q.groundtruth.dims()) {
    throw InvalidArgument(std::format("--k {} exceeds the ground-truth width {} of {}", args.k,
                                      q.groundtruth.dims(), files.groundtruth.string()));
  }
  if (args.max_queries && *args.max_queries < q.vectors.rows()) {
    q.vectors = head(q.vectors, *args.max_queries);
    q.groundtruth = head(q.groundtruth, *args.max_queries);
  }
  return q;
}

// Saves the index to `path` and says how long that took and how large the file is.
template <class Core>
nlohmann::json save_index(const Core& index, const fs::path& path) {
  const auto start = Clock::now();
  index.save(path);
  const double seconds = seconds_since(start);
  return {{"seconds", seconds}, {"file_bytes", fs::file_size(path)}};
}

// The run document of a finished sweep. What a build adds is null here.
template <class Core>
nlohmann::json run_document(const BenchArgs& args, const nlohmann::json& env,
                            const DatasetFiles& files, const Core& index, std::size_t n_queries,
                            const std::string& name_suffix, nlohmann::json points) {
  const IndexStats stats = index.stats();
  const IndexParams& params = index.params();
  return {
      {"schema_version", schema_version_v2},
      {"kind", "run"},
      {"name", std::format("vindex-{}-M{}-efc{}{}", files.name, params.m, params.ef_construction,
                           name_suffix)},
      {"library",
       {{"name", "vindex"},
        {"version", env.value("library_version", "unknown")},
        {"build", nullptr},
        {"build_flags", build_flags()}}},
      {"algorithm", "hnsw"},
      {"variant",
       {{"links", args.variant.links},
        {"visited", args.variant.visited},
        {"prefetch", args.variant.prefetch}}},
      {"distance_kernel", distance::active_kernel()},
      {"dataset",
       {{"name", files.name},
        {"n_base", stats.size},
        {"n_queries", n_queries},
        {"dims", params.dims},
        {"metric", to_string(files.metric)}}},
      {"env", env},
      {"config",
       {{"k", args.k},
        {"threads", 1},
        {"runs", args.runs},
        {"warmup", args.warmup},
        {"min_sample_seconds", args.min_sample_seconds},
        {"spread_threshold", args.spread_threshold},
        {"max_reruns", args.max_reruns},
        {"M", params.m},
        {"ef_construction", params.ef_construction},
        {"seed", params.seed},
        {"build_threads", nullptr},
        {"max_queries", args.max_queries ? nlohmann::json(*args.max_queries) : nullptr},
        {"timing", "batch QPS; per-query latency"}}},
      {"build_seconds", nullptr},
      {"build_stats",
       {{"size", stats.size},
        {"top_level", stats.top_level},
        {"parent_fallbacks", stats.parent_fallbacks},
        {"level_counts", stats.level_counts}}},
      {"links_bytes", index.links_bytes()},
      {"peak_rss_bytes", peak_rss_bytes()},
      {"points", std::move(points)},
  };
}

// --open-index: a saved index instead of a build. One sample per process: a second open would find
// the file in memory.
nlohmann::json run_opened(const BenchArgs& args, const fs::path& path, const nlohmann::json& env) {
  using Core = detail::IndexCore<DefaultGraph>;
  const DatasetFiles files = resolve_dataset(args.dataset, args.data_dir);
  if (files.hdf5) {
    (void)load_hdf5_f32(files.base, "train");  // throws a clear error until the reader exists
  }
  const Queries queries = load_queries(files, std::nullopt, args);  // before the clock starts
  const bool mmap = args.open_mode == "mmap";
  const std::size_t n_first = std::min<std::size_t>(1000, queries.vectors.rows());
  const std::size_t ef = args.ef_search.front();

  const PageIns before_open = page_ins();
  const auto start = Clock::now();
  const Core index(
      persist::IndexFile(path, mmap ? persist::RowCheck::skip : persist::RowCheck::full));
  const double open_seconds = seconds_since(start);
  const nlohmann::json open_pages = since(before_open);

  if (index.params().dims != queries.vectors.dims() || index.params().metric != files.metric) {
    throw InvalidArgument(
        std::format("--open-index: {} was not built from {}", path.string(), files.name));
  }
  if (!index.quantized() && args.rerank_k != std::vector<std::size_t>{0}) {
    throw InvalidArgument("--rerank-k: the index in --open-index is not int8");
  }
  // An fvecs row is its length and its values.
  const std::size_t n_base =
      fs::file_size(files.base) / (sizeof(std::int32_t) + (index.params().dims * sizeof(float)));
  if (index.stats().size != n_base) {
    throw InvalidArgument(std::format("--open-index: {} has {} vectors, but {} has {}",
                                      path.string(), index.stats().size, files.name, n_base));
  }
  const std::size_t rerank_k = args.rerank_k.front();
  const PageIns before_queries = page_ins();
  const auto queries_start = Clock::now();
  (void)index.search(queries.vectors.row(0), args.k, ef, rerank_k);
  const double first_result = seconds_since(queries_start);
  for (std::size_t q = 1; q < n_first; ++q) {
    (void)index.search(queries.vectors.row(q), args.k, ef, rerank_k);
  }
  const double first_queries = seconds_since(queries_start);
  nlohmann::json open = {
      {"mode", args.open_mode},
      {"file_bytes", fs::file_size(path)},
      {"seconds", open_seconds},
      {"pages", open_pages},
      {"first_result_seconds", open_seconds + first_result},  // from the start of the open
      {"first_queries",
       {{"n", n_first},
        {"ef_search", ef},
        {"rerank_k", rerank_k},
        {"seconds", first_queries},
        {"pages", since(before_queries)}}},
      {"memory", memory_json(index)},  // after them, so that it doesn't warm anything up
  };

  nlohmann::json points = nlohmann::json::array();
  if (index.quantized()) {
    for (const std::size_t depth : args.rerank_k) {
      sweep_points(index, args, queries.vectors, queries.groundtruth, depth, points);
    }
  } else {
    sweep_points(index, args, queries.vectors, queries.groundtruth, std::nullopt, points);
  }
  nlohmann::json doc =
      run_document(args, env, files, index, queries.vectors.rows(),
                   (index.quantized() ? "-int8-" : "-") + args.open_mode, std::move(points));
  if (index.quantized()) {
    doc["config"]["quant"] = "int8";
    doc["config"]["rerank_k"] = args.rerank_k;
  }
  doc["open"] = std::move(open);
  return doc;
}

// One variant's run. Core is detail::IndexCore<Graph>: the public Index's own code path, with the
// variant's graph (run_hnsw picks it).
template <class Core>
nlohmann::json run_hnsw_with(const BenchArgs& args, const nlohmann::json& env) {
  const DatasetFiles files = resolve_dataset(args.dataset, args.data_dir);
  if (files.hdf5) {
    (void)load_hdf5_f32(files.base, "train");  // throws a clear error until the reader exists
  }
  Matrix<float> base = load_fvecs(files.base);
  const Queries loaded = load_queries(files, base.dims(), args);
  const Matrix<float>& queries = loaded.vectors;
  const Matrix<std::uint32_t>& gt = loaded.groundtruth;

  Core index(IndexParams{.dims = base.dims(),
                         .metric = files.metric,
                         .m = args.m,
                         .ef_construction = args.ef_construction,
                         .capacity = base.rows(),
                         .seed = args.seed});
  const auto build_start = Clock::now();
  index.add_batch(base, args.build_threads);
  const double build_seconds = seconds_since(build_start);
  if (args.quant == "int8") {
    base = Matrix<float>();  // the loader's copy would hide what quantize() frees
  }

  nlohmann::json points = nlohmann::json::array();
  sweep_points(index, args, queries, gt, std::nullopt, points);

  nlohmann::json saved;  // --save-index only
  if constexpr (std::same_as<Core, detail::IndexCore<DefaultGraph>>) {
    if (args.save_index) {
      fs::create_directories(*args.save_index);
      saved["f32"] = save_index(index, *args.save_index / "f32.vidx");
    }
  }

  nlohmann::json memory;  // --quant int8 only
  double quantize_seconds = 0.0;
  if (args.quant == "int8") {
    memory["f32"] = memory_json(index);
    const fs::path results_dir = args.out ? args.out->parent_path() : args.out_dir;
    const fs::path dir = results_dir.empty() ? fs::path(".") : results_dir;
    fs::create_directories(dir);
    const auto start = Clock::now();
    index.quantize(dir / std::format("vindex-f32-{}.tmp", ::getpid()));
    quantize_seconds = seconds_since(start);
    memory["int8"] = memory_json(index);
    for (const std::size_t rerank_k : args.rerank_k) {
      sweep_points(index, args, queries, gt, rerank_k, points);
    }
    memory["int8_after_search"] = memory_json(index);
    if constexpr (std::same_as<Core, detail::IndexCore<DefaultGraph>>) {
      if (args.save_index) {
        saved["int8"] = save_index(index, *args.save_index / "int8.vidx");
      }
    }
  }

  nlohmann::json doc = run_document(args, env, files, index, queries.rows(),
                                    args.variant.suffix() + quant_suffix(args), std::move(points));
  doc["build_seconds"] = build_seconds;
  doc["config"]["build_threads"] = args.build_threads;
  if (args.save_index) {
    doc["saved"] = std::move(saved);
  }
  if (args.quant == "int8") {
    doc["config"]["quant"] = args.quant;
    doc["config"]["rerank_k"] = args.rerank_k;
    doc["quantize_seconds"] = quantize_seconds;
    doc["memory"] = std::move(memory);
  }
  return doc;
}

}  // namespace

void check_kernel_request() {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): called before any thread starts
  const char* const wanted = std::getenv("VINDEX_KERNEL");
  if (wanted == nullptr || std::string_view(wanted).empty()) {
    return;
  }
  if (std::string_view(wanted) != distance::active_kernel()) {
    throw InvalidArgument(std::format("VINDEX_KERNEL={}: this machine would run {} instead", wanted,
                                      distance::active_kernel()));
  }
}

nlohmann::json run_hnsw(const BenchArgs& args, const nlohmann::json& env) {
  using detail::IndexCore;
  const Variant& v = args.variant;
  if (std::ranges::find(supported_variants(), v) == supported_variants().end()) {
    throw InvalidArgument(std::format("run_hnsw: variant {} is not built", v.str()));
  }
  if (args.open_index) {
    return run_opened(args, *args.open_index, env);
  }
  if (v.links == "nested") {
    return run_hnsw_with<IndexCore<detail::NestedGraph>>(args, env);
  }
  if (v.visited == "unordered") {
    return run_hnsw_with<IndexCore<detail::UnorderedGraph>>(args, env);
  }
  if (v.visited == "bitset") {
    return run_hnsw_with<IndexCore<detail::BitsetGraph>>(args, env);
  }
  if (v.prefetch == "next") {
    return run_hnsw_with<IndexCore<detail::NextPrefetchGraph>>(args, env);
  }
  if (v.prefetch == "all") {
    return run_hnsw_with<IndexCore<detail::AllPrefetchGraph>>(args, env);
  }
  return run_hnsw_with<IndexCore<DefaultGraph>>(args, env);
}

fs::path default_output_path(const BenchArgs& args, const nlohmann::json& env) {
  const std::string commit = env.value("git_commit", "unknown");
  const std::string sha = commit.size() >= 7 ? commit.substr(0, 7) : "unknown";
  std::string date = env.value("timestamp_utc", "unknown");  // 2026-12-08T21:00:00Z
  std::erase(date, '-');
  date = date.substr(0, 8);
  if (args.open_index) {
    return args.out_dir / std::format("vindex-hnsw-{}-open-{}-{}-{}-{}.json", args.dataset,
                                      args.open_index->stem().string(), args.open_mode, date, sha);
  }
  if (args.algorithm == "hnsw") {
    return args.out_dir /
           std::format("vindex-hnsw-{}-M{}-efc{}{}{}-{}-{}.json", args.dataset, args.m,
                       args.ef_construction, args.variant.suffix() + quant_suffix(args),
                       args.build_threads > 1 ? std::format("-bt{}", args.build_threads) : "", date,
                       sha);
  }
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
