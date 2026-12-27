#include "service.hpp"

#include <array>
#include <chrono>
#include <exception>
#include <format>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <utility>

#include "collection.hpp"
#include "vindex/index.hpp"
#include "wal_format.hpp"

namespace vindex::server {

namespace {

using nlohmann::json;

struct RouteInfo {
  Route route;
  std::string_view name;
  std::string_view method;
  std::string_view target;  // for a collection: what follows its name
  bool of_collection;
  Access needs;
};

constexpr std::array routes{
    RouteInfo{.route = Route::health,
              .name = "health",
              .method = "GET",
              .target = "/health",
              .of_collection = false,
              .needs = Access::none},
    RouteInfo{.route = Route::metrics,
              .name = "metrics",
              .method = "GET",
              .target = "/metrics",
              .of_collection = false,
              .needs = Access::read},
    RouteInfo{.route = Route::create,
              .name = "create",
              .method = "PUT",
              .target = "",
              .of_collection = true,
              .needs = Access::write},
    RouteInfo{.route = Route::upsert,
              .name = "upsert",
              .method = "POST",
              .target = "/points",
              .of_collection = true,
              .needs = Access::write},
    RouteInfo{.route = Route::remove,
              .name = "remove",
              .method = "DELETE",
              .target = "/points",
              .of_collection = true,
              .needs = Access::write},
    RouteInfo{.route = Route::search,
              .name = "search",
              .method = "POST",
              .target = "/search",
              .of_collection = true,
              .needs = Access::read},
    RouteInfo{.route = Route::snapshot,
              .name = "snapshot",
              .method = "POST",
              .target = "/snapshot",
              .of_collection = true,
              .needs = Access::write},
    RouteInfo{.route = Route::stats,
              .name = "stats",
              .method = "GET",
              .target = "/stats",
              .of_collection = true,
              .needs = Access::read},
};

Access needed(Route route) {
  for (const RouteInfo& info : routes) {
    if (info.route == route) {
      return info.needs;
    }
  }
  return Access::read;  // an unknown path tells nothing to someone without a token
}

std::string_view metric_name(Metric metric) {
  switch (metric) {
    case Metric::l2:
      return "l2";
    case Metric::inner_product:
      return "ip";
    case Metric::cosine:
      return "cosine";
  }
  return "unknown";
}

ApiError bad_name() {
  return {.status = 400,
          .code = "invalid_request",
          .message =
              "a collection's name has 1 to 64 of a-z, 0-9, '_' and '-', and starts with a "
              "letter or digit"};
}

std::string stats_json(const Collection& collection) {
  const CollectionStats stats = collection.stats();
  const IndexStats index = collection.index_stats();
  const IndexMemory memory = collection.memory();
  const IndexParams params = collection.params();
  const std::size_t stored = stats.size + stats.removed;
  return json{
      {"size", stats.size},
      {"removed", stats.removed},
      {"tombstone_ratio",
       stored == 0 ? 0.0 : static_cast<double>(stats.removed) / static_cast<double>(stored)},
      {"last_lsn", stats.last_lsn},
      {"snapshot_lsn", stats.snapshot_lsn},
      {"syncs", stats.syncs},
      {"compacting", stats.compacting},
      {"stopped", stats.stopped},
      {"level_counts", index.level_counts},
      {"mean_degree", index.mean_degree},
      {"memory_bytes", {{"vectors", memory.f32_heap_bytes}, {"links", memory.link_bytes}}},
      {"params",
       {{"dims", params.dims},
        {"metric", metric_name(params.metric)},
        {"m", params.m},
        {"ef_construction", params.ef_construction},
        {"capacity", params.capacity}}}}
      .dump();
}

}  // namespace

Target find_route(std::string_view method, std::string_view target) {
  constexpr std::string_view prefix = "/collections/";
  std::string_view name;
  std::string_view rest = target;
  const bool of_collection = target.starts_with(prefix);
  if (of_collection) {
    rest.remove_prefix(prefix.size());
    name = rest.substr(0, rest.find('/'));
    rest.remove_prefix(name.size());
  }
  for (const RouteInfo& info : routes) {
    if (info.of_collection == of_collection && info.method == method && info.target == rest) {
      return {.route = info.route, .name = std::string(name)};
    }
  }
  return {};
}

std::string_view route_name(Route route) {
  for (const RouteInfo& info : routes) {
    if (info.route == route) {
      return info.name;
    }
  }
  return "unknown";
}

Service::Service(const Settings& settings, Collections& collections, Metrics& metrics,
                 std::function<void(std::string_view)> log)
    : settings_(settings),
      collections_(collections),
      metrics_(metrics),
      log_(std::move(log)),
      searches_(static_cast<std::ptrdiff_t>(settings.searches)) {}

std::optional<ApiError> Service::refuse(const RequestHead& head) const {
  const Target target = find_route(head.method, head.target);
  const Access needs = needed(target.route);
  if (needs != Access::none) {
    const Access has = access_of(head.authorization, settings_);
    if (has == Access::none) {
      return ApiError{.status = 401,
                      .code = "unauthorized",
                      .message = "send a token as 'Authorization: Bearer <token>'"};
    }
    if (has == Access::read && needs == Access::write) {
      return ApiError{.status = 403, .code = "forbidden", .message = "this needs the write token"};
    }
  }
  if (!valid_target(head.target)) {
    return bad_name();
  }
  if (target.route == Route::unknown) {
    return ApiError{.status = 404,
                    .code = "not_found",
                    .message = "there is no such path, or not with this method"};
  }
  if (!target.name.empty() && !valid_name(target.name)) {
    return bad_name();
  }
  if (head.chunked) {
    return ApiError{
        .status = 411, .code = "length_required", .message = "send the body with a Content-Length"};
  }
  const std::size_t most = target.route == Route::search ? settings_.limits.search_body_bytes
                                                         : settings_.limits.body_bytes;
  if (head.content_length > most) {
    return ApiError{
        .status = 413,
        .code = "too_large",
        .message = std::format("the body has {} bytes, {} are allowed", head.content_length, most)};
  }
  return std::nullopt;
}

Answer Service::answer(const Target& target, std::string_view body) {
  const Limits& limits = settings_.limits;
  if (target.route == Route::health) {
    return {.body = R"({"status":"ok"})"};
  }
  if (target.route == Route::metrics) {
    return {.body = metrics_.text(collections_), .type = "text/plain; version=0.0.4"};
  }
  if (target.route == Route::create) {
    const bool created = collections_.create(target.name, read_params(body, limits));
    return {.status = created ? 201 : 200, .body = json{{"name", target.name}}.dump()};
  }
  const std::shared_ptr<Collection> collection = collections_.get(target.name);
  switch (target.route) {
    case Route::upsert: {
      Upsert points = read_points(body, collection->params().dims, limits);
      const std::size_t n = points.size();
      collection->upsert(std::move(points));
      metrics_.upserted(target.name, n);
      return {.body = json{{"upserted", n}}.dump()};
    }
    case Route::remove: {
      Remove ids = read_ids(body, limits);
      const std::size_t n = ids.size();
      collection->remove(std::move(ids));
      return {.body = json{{"processed", n}}.dump()};
    }
    case Route::search:
      return {.body = search(target.name, *collection, body)};
    case Route::snapshot:
      collection->snapshot();
      return {.body = json{{"lsn", collection->stats().snapshot_lsn}}.dump()};
    case Route::stats:
      return {.body = stats_json(*collection)};
    case Route::unknown:
    case Route::health:
    case Route::metrics:
    case Route::create:
      break;
  }
  throw std::logic_error("a route without an answer");
}

std::string Service::search(const std::string& name, const Collection& collection,
                            std::string_view body) {
  const SearchRequest request = read_search(body, collection.params().dims, settings_.limits);
  // Each running search needs memory for every slot of the index, so only so many run at once.
  searches_.acquire();
  struct Release {
    std::counting_semaphore<>& semaphore;
    explicit Release(std::counting_semaphore<>& s) : semaphore(s) {}
    Release(const Release&) = delete;
    Release& operator=(const Release&) = delete;
    Release(Release&&) = delete;
    Release& operator=(Release&&) = delete;
    ~Release() { semaphore.release(); }
  };
  SearchWithStats found;
  {
    const Release release(searches_);
    const auto start = std::chrono::steady_clock::now();
    found = collection.search_with_stats(request.vector, request.k, request.ef, request.filter);
    metrics_.searched(name, std::chrono::steady_clock::now() - start,
                      found.stats.distance_computations);
  }
  return results_json(found.neighbors);
}

ApiError Service::failed(const std::exception_ptr& exception, std::string_view request_id) {
  ApiError error = api_error(exception);
  if (error.status == 500) {
    try {
      std::rethrow_exception(exception);
    } catch (const std::exception& e) {
      log_(std::format("request {} failed: {}", request_id, e.what()));
    } catch (...) {
      log_(std::format("request {} failed with something that isn't a std::exception", request_id));
    }
  }
  return error;
}

}  // namespace vindex::server
