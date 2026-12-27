#pragma once

// What the server answers to each request (ADR 0016), without HTTP itself: http_server.cpp turns
// requests into these calls.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <semaphore>
#include <string>
#include <string_view>

#include "api.hpp"
#include "collections.hpp"
#include "metrics.hpp"
#include "settings.hpp"

namespace vindex::server {

enum class Route : std::uint8_t {
  unknown,
  health,
  create,
  upsert,
  remove,
  search,
  snapshot,
  stats,
  metrics,
};

struct Target {
  Route route = Route::unknown;
  std::string name;  // of the collection
};

/// `target` as it was sent, not decoded.
[[nodiscard]] Target find_route(std::string_view method, std::string_view target);

/// For logs and metrics, such as "search". Has no part of the request in it.
[[nodiscard]] std::string_view route_name(Route route);

/// What is known of a request before its body is read.
struct RequestHead {
  std::string_view method;
  std::string_view target;
  std::string_view authorization;
  std::uint64_t content_length = 0;
  bool chunked = false;  // a body without a length
};

struct Answer {
  int status = 200;
  std::string body;
  const char* type = "application/json";
};

/// Any number of threads may use it at once.
class Service {
 public:
  /// All must outlive the service. `log` gets details that a client doesn't.
  Service(const Settings& settings, Collections& collections, Metrics& metrics,
          std::function<void(std::string_view)> log);

  /// Why a request is refused without reading its body, if it is.
  [[nodiscard]] std::optional<ApiError> refuse(const RequestHead& head) const;

  /// Answers a request that refuse() let through. Throws what api_error() understands.
  [[nodiscard]] Answer answer(const Target& target, std::string_view body);

  /// api_error(), and logs what the client isn't told.
  [[nodiscard]] ApiError failed(const std::exception_ptr& exception, std::string_view request_id);

 private:
  [[nodiscard]] std::string search(const std::string& name, const Collection& collection,
                                   std::string_view body);

  const Settings& settings_;
  Collections& collections_;
  Metrics& metrics_;
  std::function<void(std::string_view)> log_;
  std::counting_semaphore<> searches_;
};

}  // namespace vindex::server
