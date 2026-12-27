#include "collections.hpp"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <format>
#include <limits>
#include <system_error>
#include <utility>

#include "api.hpp"
#include "index_core.hpp"
#include "vindex/error.hpp"

namespace vindex::server {

namespace fs = std::filesystem;

namespace {

/// A Collection can't be moved, so it is built where it stays.
struct Holder {
  Collection collection;
  template <class Make>
  explicit Holder(const Make& make) : collection(make()) {}
};
template <class Make>
std::shared_ptr<Collection> hold(const Make& make) {
  const auto holder = std::make_shared<Holder>(make);
  return {holder, &holder->collection};
}

/// The seed isn't something a client can choose.
bool same(const IndexParams& a, const IndexParams& b) {
  return a.dims == b.dims && a.metric == b.metric && a.m == b.m &&
         a.ef_construction == b.ef_construction && a.capacity == b.capacity;
}

RequestError unavailable_error(const std::string& name) {
  return RequestError(
      {.status = 503,
       .code = "collection_unavailable",
       .message = std::format("collection {} couldn't be opened; see the server's log", name)});
}

std::size_t saturating_add(std::size_t a, std::size_t b) {
  return b > std::numeric_limits<std::size_t>::max() - a ? std::numeric_limits<std::size_t>::max()
                                                         : a + b;
}

}  // namespace

std::size_t reserved_memory(const IndexParams& params, std::size_t searches) {
  // Label (8), the way back from it (about 40 in a hash map), parent, child count and level.
  constexpr std::size_t bookkeeping = 64;
  const IndexMemory memory = detail::planned_memory(params);
  // capacity < 2^32 and searches <= 4096 (settings), so this fits.
  const std::size_t rest = params.capacity * (bookkeeping + (sizeof(std::uint32_t) * searches));
  return saturating_add(saturating_add(memory.f32_heap_bytes, memory.link_bytes), rest);
}

Collections::Collections(fs::path data, CollectionsOptions options)
    : data_(std::move(data)), options_(std::move(options)), lock_(data_ / "LOCK") {
  for (const std::string& name : persist::list_directory(data_)) {
    std::error_code error;
    if (!fs::is_directory(data_ / name, error)) {
      continue;
    }
    if (!valid_name(name)) {
      options_.log(std::format("{}: ignored, because it can't be a collection's name",
                               (data_ / name).string()));
      continue;
    }
    try {
      if (Collection::unfinished(data_ / name)) {
        options_.log(std::format("{}: ignored an unfinished creation", (data_ / name).string()));
        continue;
      }
      collections_[name] =
          hold([&] { return Collection::open(data_ / name, options_.collection(name)); });
    } catch (const std::exception& e) {
      collections_[name] = nullptr;
      options_.log(std::format("collection {} can't be opened: {}", name, e.what()));
    }
  }
}

bool Collections::create(const std::string& name, const IndexParams& params) {
  const std::scoped_lock creating(creating_);
  std::size_t reserved = 0;
  {
    const std::shared_lock lock(mutex_);
    if (const auto found = collections_.find(name); found != collections_.end()) {
      if (found->second == nullptr) {
        throw unavailable_error(name);
      }
      if (same(found->second->params(), params)) {
        return false;
      }
      throw RequestError(
          {.status = 409,
           .code = "exists",
           .message = std::format("collection {} exists with other parameters", name)});
    }
    if (collections_.size() >= options_.max_count) {
      throw InvalidArgument(
          std::format("there are {} collections already, the most allowed", collections_.size()));
    }
    for (const auto& [other, collection] : collections_) {
      if (collection != nullptr) {
        reserved =
            saturating_add(reserved, reserved_memory(collection->params(), options_.searches));
      }
    }
  }
  const std::size_t wanted = reserved_memory(params, options_.searches);
  if (saturating_add(reserved, wanted) > options_.max_memory) {
    throw InvalidArgument(std::format(
        "the collection would need {} bytes when full; {} of {} are left", wanted,
        options_.max_memory - std::min(reserved, options_.max_memory), options_.max_memory));
  }
  auto collection =
      hold([&] { return Collection::create(data_ / name, params, options_.collection(name)); });
  const std::unique_lock lock(mutex_);
  collections_[name] = std::move(collection);
  return true;
}

std::shared_ptr<Collection> Collections::get(const std::string& name) const {
  const std::shared_lock lock(mutex_);
  const auto found = collections_.find(name);
  if (found == collections_.end()) {
    throw RequestError(
        {.status = 404, .code = "not_found", .message = std::format("no collection {}", name)});
  }
  if (found->second == nullptr) {
    throw unavailable_error(name);
  }
  return found->second;
}

std::vector<std::pair<std::string, std::shared_ptr<Collection>>> Collections::all() const {
  std::vector<std::pair<std::string, std::shared_ptr<Collection>>> out;
  const std::shared_lock lock(mutex_);
  for (const auto& [name, collection] : collections_) {
    if (collection != nullptr) {
      out.emplace_back(name, collection);
    }
  }
  return out;
}

std::size_t Collections::unavailable() const {
  std::size_t n = 0;
  const std::shared_lock lock(mutex_);
  for (const auto& [name, collection] : collections_) {
    n += collection == nullptr ? 1U : 0U;
  }
  return n;
}

}  // namespace vindex::server
