#pragma once

#include <mutex>
#include <string>
#include <string_view>

namespace vindex::test {

/// Keeps what a collection logs. Has a lock, because the collection logs from its writing thread
/// while the test reads.
class Log {
 public:
  void add(std::string_view line) {
    const std::scoped_lock lock(mutex_);
    text_.append(line).append("\n");
  }
  [[nodiscard]] bool has(std::string_view part) const {
    const std::scoped_lock lock(mutex_);
    return text_.find(part) != std::string::npos;
  }

 private:
  mutable std::mutex mutex_;
  std::string text_;
};

}  // namespace vindex::test
