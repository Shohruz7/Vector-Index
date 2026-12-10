#pragma once

// Environment metadata recorded in every results file (CONVENTIONS: benchmark rule 2).

#include <nlohmann/json.hpp>
#include <string>

namespace vindex::bench {

/// git_commit, git_dirty, cpu_model, arch, os, compiler, build_type, hardware_threads,
/// library_version, timestamp_utc. Unknown values are the string "unknown", never invented.
/// The hostname is deliberately not recorded.
[[nodiscard]] nlohmann::json collect_env();

/// Asks the OS to keep this thread on fast cores, then describes the placement for the results
/// (ADR 0010). macOS: QoS user-interactive (no hard pinning exists), e.g.
/// "none (macOS QoS user-interactive)". Linux: the CPU list this process may run on, e.g.
/// "affinity:2" when bench/sweep.py started it under taskset, or "none (affinity 0-7)".
[[nodiscard]] std::string apply_qos_and_describe_pinning();

}  // namespace vindex::bench
