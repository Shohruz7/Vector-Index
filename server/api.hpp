#pragma once

// What the HTTP API accepts and answers, without HTTP (ADR 0016): JSON bodies, limits, names and
// the table of errors.

#include <cstddef>
#include <exception>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "vindex/filter.hpp"
#include "vindex/index.hpp"
#include "wal_format.hpp"

namespace vindex::server {

struct Limits {
  std::size_t body_bytes = std::size_t{32} << 20U;
  std::size_t search_body_bytes = std::size_t{1} << 20U;
  std::size_t nesting = 8;
  std::size_t batch = 10'000;  // points or ids in one request
  std::size_t k = 1'000;
  std::size_t ef = 4'096;  // also for ef_construction
  std::size_t dims = 4'096;
};

struct SearchRequest {
  std::vector<float> vector;
  std::size_t k = 10;
  std::size_t ef = 64;  // read_search() raises it to k
  Filter filter;
};

/// A request that is answered with an error.
struct ApiError {
  int status = 500;
  std::string code;  // for programs; doesn't change
  std::string message;
  bool retry_later = false;  // send Retry-After
};

/// Thrown by handlers for errors that aren't a library exception.
class RequestError : public std::exception {
 public:
  explicit RequestError(ApiError error) : error_(std::move(error)) {}
  [[nodiscard]] const ApiError& error() const noexcept { return error_; }
  [[nodiscard]] const char* what() const noexcept override { return error_.message.c_str(); }

 private:
  ApiError error_;
};

// Bodies of requests. Each throws InvalidArgument, naming the field, for anything that isn't
// exactly what ADR 0016 describes, unknown fields included.

[[nodiscard]] IndexParams read_params(std::string_view body, const Limits& limits);
/// `dims`: the length each vector must have.
[[nodiscard]] Upsert read_points(std::string_view body, std::size_t dims, const Limits& limits);
[[nodiscard]] Remove read_ids(std::string_view body, const Limits& limits);
[[nodiscard]] SearchRequest read_search(std::string_view body, std::size_t dims,
                                        const Limits& limits);

// Answers, as JSON text.

[[nodiscard]] std::string results_json(std::span<const Neighbor> neighbors);
[[nodiscard]] std::string error_json(const ApiError& error, std::string_view request_id);

/// The answer to an exception that a handler threw. Details of an unexpected one are not in it.
[[nodiscard]] ApiError api_error(const std::exception_ptr& exception);

/// 1 to 64 of a-z, 0-9, '_' and '-', starting with a letter or digit. Safe as a directory name.
[[nodiscard]] bool valid_name(std::string_view name);

/// Whether a request target, as it was sent, is well-formed. Below /collections/ only the
/// characters of names and '/' are, with no empty part: the HTTP library decodes %2F and %2E before
/// it looks for a route.
[[nodiscard]] bool valid_target(std::string_view target);

}  // namespace vindex::server
