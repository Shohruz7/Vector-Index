#include "uploader.hpp"

#include <algorithm>
#include <format>
#include <system_error>
#include <utility>

#include "persist/process.hpp"

namespace vindex::server {

namespace fs = std::filesystem;

Uploader::Uploader(UploaderOptions options)
    : options_(std::move(options)), thread_([this](const std::stop_token& stop) { run(stop); }) {}

Uploader::~Uploader() {
  thread_.request_stop();
  thread_.join();
}

void Uploader::add(const std::string& collection, const fs::path& snapshot) {
  {
    const std::scoped_lock lock(mutex_);
    Waiting& waiting = waiting_[collection];  // keeps the time of the next try after a failure
    waiting.snapshot = fs::absolute(snapshot);
  }
  wake_.notify_one();
}

void Uploader::run(const std::stop_token& stop) {
  std::unique_lock lock(mutex_);
  while (!stop.stop_requested()) {
    const auto next = std::ranges::min_element(
        waiting_, {}, [](const auto& entry) noexcept { return entry.second.not_before; });
    if (next == waiting_.end()) {
      wake_.wait(lock, stop, [this] { return !waiting_.empty(); });
      continue;
    }
    if (const Clock::time_point when = next->second.not_before; when > Clock::now()) {
      // A snapshot of another collection could be ready earlier.
      const std::size_t count = waiting_.size();
      wake_.wait_until(lock, stop, when, [&] { return waiting_.size() != count; });
      continue;
    }
    const std::string collection = next->first;
    const fs::path snapshot = next->second.snapshot;
    lock.unlock();
    upload(collection, snapshot, stop);
    lock.lock();
  }
  for (const auto& [collection, waiting] : waiting_) {
    options_.warn(std::format("{} was not uploaded before the server stopped",
                              waiting.snapshot.filename().string()),
                  collection);
  }
}

void Uploader::upload(const std::string& collection, const fs::path& snapshot,
                      const std::stop_token& stop) {
  const std::string name = snapshot.filename().string();
  const persist::ProcessResult result = persist::run_process(
      {options_.command, "s3", "cp", "--only-show-errors", "--checksum-algorithm", "CRC32C",
       snapshot.string(), std::format("{}/{}/{}", options_.url, collection, name)},
      options_.environment, stop);
  if (result.exit_code != 0 && stop.stop_requested()) {
    return;
  }
  std::error_code error;
  // The collection deletes old snapshots; a newer one was added then.
  const bool deleted = result.exit_code != 0 && !fs::exists(snapshot, error);

  std::unique_lock lock(mutex_);
  Waiting& waiting = waiting_.at(collection);
  const bool replaced = waiting.snapshot != snapshot;
  if (result.exit_code == 0 || deleted) {
    waiting.not_before = {};
    waiting.next_wait = {};
    if (!replaced) {
      waiting_.erase(collection);
    }
    lock.unlock();
    options_.log(std::format("{} {}", name, deleted ? "was deleted before its upload" : "uploaded"),
                 collection);
    return;
  }
  waiting.next_wait =
      std::clamp(waiting.next_wait * 2, options_.first_retry, options_.longest_retry);
  waiting.not_before = Clock::now() + waiting.next_wait;
  const auto wait = waiting.next_wait;
  lock.unlock();
  options_.on_failure(collection);
  options_.warn(std::format("uploading {} failed ({}), next try in {} ms: {}", name,
                            result.exit_code, wait.count(), result.output),
                collection);
}

std::map<std::string, std::string> without_settings(
    std::map<std::string, std::string> environment) {
  std::erase_if(environment, [](const auto& entry) { return entry.first.starts_with("VINDEX_"); });
  return environment;
}

}  // namespace vindex::server
