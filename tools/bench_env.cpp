#include "bench_env.hpp"

#include <sys/utsname.h>

#include <array>
#include <bit>
#include <chrono>
#include <cstdio>
#include <format>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#include "vindex/version.hpp"

#ifdef __APPLE__
#include <mach/mach.h>
#include <pthread/qos.h>
#include <sys/sysctl.h>
#endif

namespace vindex::bench {

namespace {

struct PipeClose {
  void operator()(std::FILE* f) const noexcept { pclose(f); }
};

// Runs a fixed command (no user input reaches it) and returns its trimmed stdout, or nullopt if
// it failed.
std::optional<std::string> run(const std::string& cmd) {
  // NOLINTNEXTLINE(cert-env33-c): fixed command string built from compile-time paths only
  const std::unique_ptr<std::FILE, PipeClose> pipe(popen(cmd.c_str(), "r"));
  if (!pipe) {
    return std::nullopt;
  }
  std::string out;
  std::array<char, 256> buf{};
  while (std::fgets(buf.data(), static_cast<int>(buf.size()), pipe.get()) != nullptr) {
    out += buf.data();
  }
  while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) {
    out.pop_back();
  }
  return out;
}

std::string git(const std::string& args) {
  const auto out = run(std::format("git -C '{}' {} 2>/dev/null", VINDEX_SOURCE_DIR, args));
  return out.value_or("");
}

std::string cpu_model() {
#ifdef __APPLE__
  std::array<char, 256> buf{};
  std::size_t len = buf.size();
  if (sysctlbyname("machdep.cpu.brand_string", buf.data(), &len, nullptr, 0) == 0) {
    return {buf.data()};
  }
  return "unknown";
#else
  std::ifstream in("/proc/cpuinfo");
  std::string line;
  std::string implementer;
  std::string part;
  const auto value = [](const std::string& l) {
    const auto colon = l.find(':');
    return colon == std::string::npos ? std::string()
                                      : l.substr(l.find_first_not_of(" \t", colon + 1));
  };
  while (std::getline(in, line)) {
    if (line.starts_with("model name")) {
      return value(line);
    }
    if (line.starts_with("CPU implementer") && implementer.empty()) {
      implementer = value(line);
    }
    if (line.starts_with("CPU part") && part.empty()) {
      part = value(line);
    }
  }
  // aarch64 Linux has no "model name": record the implementer/part ids (e.g. 0x41/0xd40 =
  // Arm Neoverse V1, Graviton3) rather than guessing a marketing name.
  if (!implementer.empty() || !part.empty()) {
    return std::format("arm implementer {} part {}", implementer, part);
  }
  return "unknown";
#endif
}

std::string compiler() {
#ifdef __apple_build_version__
  return "Apple clang " __clang_version__;
#elif defined(__clang__)
  return "clang " __clang_version__;
#elif defined(__GNUC__)
  return "gcc " __VERSION__;
#else
  return "unknown";
#endif
}

}  // namespace

nlohmann::json collect_env() {
  utsname u{};
  std::string os = "unknown";
  std::string arch = "unknown";
  if (uname(&u) == 0) {
    os = std::format("{} {}", std::data(u.sysname), std::data(u.release));
    arch = std::data(u.machine);
  }

  const std::string commit = git("rev-parse HEAD");
  // Tracked files only: results files written into bench/results/ must not make later runs dirty.
  const auto status =
      run(std::format("git -C '{}' status --porcelain --untracked-files=no", VINDEX_SOURCE_DIR));

  const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
  return {
      {"git_commit", commit.empty() ? "unknown" : commit},
      {"git_dirty", (status && commit.size() == 40) ? nlohmann::json(!status->empty())
                                                    : nlohmann::json("unknown")},
      {"cpu_model", cpu_model()},
      {"arch", arch},
      {"os", os},
      {"compiler", compiler()},
      {"build_type", VINDEX_BUILD_TYPE},
      // Empty for a release build. The tsan preset is also RelWithDebInfo, so build_type alone
      // can't tell a sanitizer binary apart; bench/analyze.py refuses to cite one.
      {"sanitizers", VINDEX_SANITIZERS},
      {"hardware_threads", std::thread::hardware_concurrency()},
      {"library_version", std::string(vindex::version())},
      {"timestamp_utc", std::format("{:%FT%TZ}", now)},
  };
}

std::string apply_qos_and_describe_pinning() {
#ifdef __APPLE__
  // macOS has no public way to pin a thread to a core; user-interactive QoS is the strongest
  // request for performance cores.
  const int rc = pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  return rc == 0 ? "none (macOS QoS user-interactive)" : "none (macOS QoS request failed)";
#else
  std::ifstream in("/proc/self/status");
  std::string line;
  while (std::getline(in, line)) {
    if (line.starts_with("Cpus_allowed_list:")) {
      const auto pos = line.find_first_not_of(" \t", line.find(':') + 1);
      const std::string cpus = pos == std::string::npos ? "" : line.substr(pos);
      const bool single =
          !cpus.empty() && cpus.find_first_not_of("0123456789") == std::string::npos;
      return single ? "affinity:" + cpus : "none (affinity " + cpus + ")";
    }
  }
  return "unknown";
#endif
}

ProcessMemory process_memory() {
  ProcessMemory out;
#ifdef __APPLE__
  // task_info fills an integer array; bit_cast gives it its type without a reinterpret_cast.
  std::array<integer_t, TASK_VM_INFO_COUNT> raw{};
  mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
  if (task_info(mach_task_self(), TASK_VM_INFO, raw.data(), &count) == KERN_SUCCESS) {
    const auto info = std::bit_cast<task_vm_info_data_t>(raw);
    out.resident_bytes = info.resident_size;
    out.anonymous_bytes = info.internal;
    out.file_backed_bytes = info.external;
    out.footprint_bytes = info.phys_footprint;
  }
#else
  std::ifstream status("/proc/self/status");
  std::string key;
  while (status >> key) {
    std::optional<std::size_t>* field = nullptr;
    if (key == "VmRSS:") {
      field = &out.resident_bytes;
    } else if (key == "RssAnon:") {
      field = &out.anonymous_bytes;
    } else if (key == "RssFile:") {
      field = &out.file_backed_bytes;
    }
    std::size_t kib = 0;
    if (field != nullptr && status >> kib) {
      *field = kib * 1024;
    }
    status.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
  }
#endif
  return out;
}

}  // namespace vindex::bench
