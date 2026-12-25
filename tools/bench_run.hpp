#pragma once

// The brute-force benchmark run and its results file (schema: bench/SCHEMA.md).

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "bench_args.hpp"
#include "vindex/matrix.hpp"
#include "vindex/metric.hpp"

namespace vindex::bench {

inline constexpr int schema_version = 1;     // brute-force documents (M1)
inline constexpr int schema_version_v2 = 2;  // hnsw run documents (M3)

struct DatasetFiles {
  std::string name;
  std::filesystem::path base;
  std::filesystem::path query;
  std::filesystem::path groundtruth;
  Metric metric = Metric::l2;
  bool hdf5 = false;  // base/query/groundtruth are datasets inside one HDF5 file
};

/// Maps a dataset name to its files under data_dir (layout from scripts/fetch_data.sh).
/// Throws InvalidArgument for an unknown name.
[[nodiscard]] DatasetFiles resolve_dataset(const std::string& name,
                                           const std::filesystem::path& data_dir);

/// Loads the dataset, runs `warmup` + `runs` brute-force passes and returns the results document.
/// QPS comes from one batch call per run (load and setup excluded). With threads == 1, a separate
/// per-query pass per run also records p50/p99 latency; with threads > 1 latency is null.
/// Throws InvalidArgument if k exceeds the ground-truth width (before any timed pass).
/// Throws vindex::Error subclasses on bad data or arguments.
[[nodiscard]] nlohmann::json run_bruteforce(const BenchArgs& args, const nlohmann::json& env);

/// QPS sampling rules shared with bench/timing.py (bench/SCHEMA.md, schema v2).
struct QpsSampling {
  std::size_t runs = 3;             // samples per attempt
  double min_sample_seconds = 0.0;  // a sample repeats the query set until it lasts >= this
  double spread_threshold = 0.10;   // (max - min) / median above this -> another attempt
  std::size_t max_reruns = 2;       // attempts after the first; then the point is unstable
};

struct QpsResult {
  std::vector<double> samples;  // final attempt
  double median = 0.0;
  double spread = 0.0;
  std::size_t reruns = 0;
  std::vector<std::vector<double>> earlier_samples;  // one list per discarded attempt
  bool unstable = false;
};

/// Measures QPS. `pass` runs the whole query set once and returns its duration in seconds (> 0).
/// A sample calls `pass` until the accumulated time reaches min_sample_seconds (at least once)
/// and is n_queries * passes / seconds. Throws InvalidArgument if runs == 0 or n_queries == 0.
[[nodiscard]] QpsResult measure_qps(const std::function<double()>& pass, std::size_t n_queries,
                                    const QpsSampling& sampling);

/// Writes `m` as a NumPy .npy file (format 1.0, '<u8', C order). Throws IoError.
void write_npy_u64(const Matrix<std::uint64_t>& m, const std::filesystem::path& path);

/// --algorithm hnsw: loads the dataset, builds one Index (single thread, labels = row ids), then
/// for every ef in args.ef_search: `warmup` batch passes, QPS via measure_qps, recall@k, and a
/// separate per-query pass per sample for p50/p99. Returns a schema v2 "run" document
/// (recall_at_k_tie_aware is null: bench/sweep.py fills it in). Writes ids_ef<ef>.npy into
/// args.ids_dir if set. Throws InvalidArgument (k wider than the ground truth, before the build)
/// and vindex::Error subclasses on bad data. With args.open_index it opens that file instead of
/// building, and the document has an "open" object with the times (bench/SCHEMA.md).
[[nodiscard]] nlohmann::json run_hnsw(const BenchArgs& args, const nlohmann::json& env);

/// Throws InvalidArgument if VINDEX_KERNEL names a kernel other than the one in use. The library
/// ignores a name it can't run; a benchmark must not, or the result would be mislabelled.
void check_kernel_request();

/// bench/results/bruteforce-<dataset>-t<threads>-<YYYYMMDD>-<shortsha>.json (CONVENTIONS rule 2).
[[nodiscard]] std::filesystem::path default_output_path(const BenchArgs& args,
                                                        const nlohmann::json& env);

/// Writes `doc` to `path`, creating parent directories. Never overwrites: if `path` exists, a
/// suffix -r2, -r3, ... is added. Returns the path actually written. Throws IoError.
std::filesystem::path write_results(const nlohmann::json& doc, const std::filesystem::path& path);

}  // namespace vindex::bench
