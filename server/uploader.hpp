#pragma once

// Copies of snapshots in S3 (ADR 0016), made by the `aws` command.

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>

namespace vindex::server {

struct UploaderOptions {
  std::string url;                                 // s3://bucket/prefix
  std::string command = "aws";                     // a path, or a name to look for in PATH
  std::map<std::string, std::string> environment;  // for the command
  std::chrono::milliseconds first_retry{1000};     // doubles after each failure
  std::chrono::milliseconds longest_retry{300'000};
  // Called from the uploading thread. Must not throw.
  std::function<void(std::string_view line, const std::string& collection)> log;
  std::function<void(std::string_view line, const std::string& collection)> warn;
  std::function<void(const std::string& collection)> on_failure;
};

/// Uploads on a thread of its own, one file at a time. Destroying it abandons what is left.
class Uploader {
 public:
  explicit Uploader(UploaderOptions options);
  Uploader(const Uploader&) = delete;
  Uploader& operator=(const Uploader&) = delete;
  Uploader(Uploader&&) = delete;
  Uploader& operator=(Uploader&&) = delete;
  ~Uploader();

  /// Uploads `snapshot` to <url>/<collection>/<file name>, soon. Replaces an older snapshot of the
  /// collection that still waits. Returns at once.
  void add(const std::string& collection, const std::filesystem::path& snapshot);

 private:
  using Clock = std::chrono::steady_clock;
  struct Waiting {
    std::filesystem::path snapshot;
    Clock::time_point not_before;
    std::chrono::milliseconds next_wait{0};
  };

  void run(const std::stop_token& stop);
  void upload(const std::string& collection, const std::filesystem::path& snapshot,
              const std::stop_token& stop);

  UploaderOptions options_;
  std::mutex mutex_;
  std::condition_variable_any wake_;
  std::map<std::string, Waiting> waiting_;
  std::jthread thread_;  // last: it uses everything above
};

/// `environment` without the server's own settings, which hold the tokens.
[[nodiscard]] std::map<std::string, std::string> without_settings(
    std::map<std::string, std::string> environment);

}  // namespace vindex::server
