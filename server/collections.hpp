#pragma once

// All collections of a server, by name (ADR 0016).

#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "collection.hpp"
#include "persist/posix_file.hpp"
#include "vindex/index.hpp"

namespace vindex::server {

struct CollectionsOptions {
  /// The options of the collection with this name.
  std::function<CollectionOptions(const std::string& name)> collection;
  std::function<void(std::string_view)> log;  // must not throw
  std::size_t max_memory = 0;                 // that create() may promise, for all together
  std::size_t searches = 1;                   // at once; each needs memory
  std::size_t max_count = 64;
};

/// Memory for a full collection: vectors, links, what else is kept per vector, and `searches` at
/// once. SIZE_MAX if that doesn't fit.
[[nodiscard]] std::size_t reserved_memory(const IndexParams& params, std::size_t searches);

/// Any number of threads may use it at once.
class Collections {
 public:
  /// Opens every collection in `data`. One that can't be opened is logged and doesn't stop the
  /// others. Throws IoError if `data` can't be read, or another server uses it.
  Collections(std::filesystem::path data, CollectionsOptions options);

  /// Creates it and returns true, or returns false if it is there with the same parameters. Throws
  /// RequestError if they differ or it couldn't be opened, InvalidArgument if a limit is in the
  /// way, and IoError. The caller has checked the name (valid_name).
  bool create(const std::string& name, const IndexParams& params);

  /// Throws RequestError if there is none, or it couldn't be opened.
  [[nodiscard]] std::shared_ptr<Collection> get(const std::string& name) const;

  [[nodiscard]] std::vector<std::pair<std::string, std::shared_ptr<Collection>>> all() const;
  /// How many couldn't be opened.
  [[nodiscard]] std::size_t unavailable() const;

 private:
  std::filesystem::path data_;
  CollectionsOptions options_;
  persist::FileLock lock_;
  std::mutex creating_;  // one at a time, and not under mutex_: it writes files
  mutable std::shared_mutex mutex_;
  std::map<std::string, std::shared_ptr<Collection>> collections_;  // null: couldn't be opened
};

}  // namespace vindex::server
