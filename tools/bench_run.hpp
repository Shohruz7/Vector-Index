#pragma once

// The brute-force benchmark run and its results file (schema: bench/SCHEMA.md).

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>

#include "bench_args.hpp"
#include "vindex/metric.hpp"

namespace vindex::bench {

inline constexpr int schema_version = 1;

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

/// bench/results/bruteforce-<dataset>-t<threads>-<YYYYMMDD>-<shortsha>.json (CONVENTIONS rule 2).
[[nodiscard]] std::filesystem::path default_output_path(const BenchArgs& args,
                                                        const nlohmann::json& env);

/// Writes `doc` to `path`, creating parent directories. Never overwrites: if `path` exists, a
/// suffix -r2, -r3, ... is added. Returns the path actually written. Throws IoError.
std::filesystem::path write_results(const nlohmann::json& doc, const std::filesystem::path& path);

}  // namespace vindex::bench
