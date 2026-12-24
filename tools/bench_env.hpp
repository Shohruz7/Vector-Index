#pragma once

// Environment metadata recorded in every results file (CONVENTIONS: benchmark rule 2).

#include <cstddef>
#include <nlohmann/json.hpp>
#include <optional>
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

/// Memory the process holds now (not the peak), split by what backs it where the OS says.
/// Linux: VmRSS, RssAnon, RssFile (/proc/self/status; shared memory, e.g. a file on tmpfs, is in
/// neither part). macOS: task_info's resident_size, internal and external, and phys_footprint (what
/// Activity Monitor calls Memory: dirty and compressed pages; resident_size can still count pages
/// the allocator has freed but kept). Linux has no footprint. Unreadable: nullopt.
struct ProcessMemory {
  std::optional<std::size_t> resident_bytes;
  std::optional<std::size_t> anonymous_bytes;
  std::optional<std::size_t> file_backed_bytes;
  std::optional<std::size_t> footprint_bytes;
};
[[nodiscard]] ProcessMemory process_memory();

}  // namespace vindex::bench
