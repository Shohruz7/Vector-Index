#pragma once

// Environment metadata recorded in every results file (CONVENTIONS: benchmark rule 2).

#include <nlohmann/json.hpp>

namespace vindex::bench {

/// git_commit, git_dirty, cpu_model, arch, os, compiler, build_type, hardware_threads,
/// library_version, timestamp_utc. Unknown values are the string "unknown", never invented.
/// The hostname is deliberately not recorded.
[[nodiscard]] nlohmann::json collect_env();

}  // namespace vindex::bench
