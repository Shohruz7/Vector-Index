#include "api.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <utility>

#include "errors.hpp"
#include "vindex/error.hpp"

namespace vindex::server {

namespace {

using nlohmann::json;

/// Checked on the text, before anything is built from it: a few bytes of brackets become a much
/// larger tree.
void check_nesting(std::string_view text, std::size_t limit) {
  std::size_t depth = 0;
  bool in_string = false;
  bool escaped = false;
  for (const char c : text) {
    if (in_string) {
      if (escaped) {
        escaped = false;
      } else if (c == '\\') {
        escaped = true;
      } else if (c == '"') {
        in_string = false;
      }
    } else if (c == '"') {
      in_string = true;
    } else if (c == '[' || c == '{') {
      if (++depth > limit) {
        throw InvalidArgument(std::format("the JSON is nested deeper than {} levels", limit));
      }
    } else if ((c == ']' || c == '}') && depth > 0) {
      --depth;
    }
  }
}

/// The body as an object that has no other fields than these.
json read_object(std::string_view body, const Limits& limits,
                 std::initializer_list<std::string_view> fields) {
  check_nesting(body, limits.nesting);
  json object;
  try {
    object = json::parse(body);
  } catch (const json::exception& e) {
    throw InvalidArgument(std::format("the body is not valid JSON: {}", e.what()));
  }
  if (!object.is_object()) {
    throw InvalidArgument("the body must be a JSON object");
  }
  for (const auto& [key, value] : object.items()) {
    if (std::ranges::find(fields, std::string_view(key)) == fields.end()) {
      throw InvalidArgument(std::format("unknown field '{}'", key));
    }
  }
  return object;
}

const json& required(const json& object, const char* field, const std::string& where = "") {
  const auto found = object.find(field);
  if (found == object.end()) {
    throw InvalidArgument(std::format("{}{} is missing", where, field));
  }
  return *found;
}

/// 2.0 and "2" are not accepted.
std::uint64_t read_uint(const json& value, const std::string& where) {
  if (!value.is_number_unsigned()) {
    throw InvalidArgument(std::format("{} must be an integer from 0 to 2^64 - 1", where));
  }
  return value.get<std::uint64_t>();
}

std::size_t read_size(const json& value, const std::string& where, std::size_t min,
                      std::size_t max) {
  const std::uint64_t n = read_uint(value, where);
  if (n < min || n > max) {
    throw InvalidArgument(std::format("{} must be from {} to {} (got {})", where, min, max, n));
  }
  return n;
}

std::uint64_t read_id(const json& value, const std::string& where) {
  const std::uint64_t id = read_uint(value, where);
  if (id == no_label) {
    throw InvalidArgument(std::format("{}: 2^64 - 1 is reserved", where));
  }
  return id;
}

std::vector<float> read_vector(const json& value, std::size_t dims, const std::string& where) {
  if (!value.is_array()) {
    throw InvalidArgument(std::format("{} must be an array of numbers", where));
  }
  if (value.size() != dims) {
    throw InvalidArgument(
        std::format("{} has {} numbers, the collection has {} dims", where, value.size(), dims));
  }
  std::vector<float> out;
  out.reserve(dims);
  for (const json& element : value) {
    if (!element.is_number()) {
      throw InvalidArgument(std::format("{}[{}] is not a number", where, out.size()));
    }
    const auto number = element.get<double>();
    if (!(std::abs(number) <= static_cast<double>(std::numeric_limits<float>::max()))) {
      throw InvalidArgument(
          std::format("{}[{}] is too large for a 32-bit float", where, out.size()));
    }
    out.push_back(static_cast<float>(number));
  }
  return out;
}

TagValue read_tag_value(const json& value, const std::string& where) {
  if (value.is_string()) {
    return value.get<std::string>();
  }
  if (value.is_number_unsigned()) {
    return value.get<std::uint64_t>();
  }
  throw InvalidArgument(
      std::format("{}: values must be strings or integers from 0 to 2^64 - 1", where));
}

/// {"key": value or list of values}, as in Python.
Filter read_filter(const json& object, const std::string& where) {
  if (!object.is_object()) {
    throw InvalidArgument(std::format("{} must be an object", where));
  }
  Filter out;
  out.reserve(object.size());
  for (const auto& [key, value] : object.items()) {
    Condition condition{.key = key, .any_of = {}};
    const std::string path = std::format("{}['{}']", where, key);
    if (value.is_array()) {
      for (const json& one : value) {
        condition.any_of.push_back(read_tag_value(one, path));
      }
    } else {
      condition.any_of.push_back(read_tag_value(value, path));
    }
    out.push_back(std::move(condition));
  }
  return out;
}

Point read_point(const json& value, std::size_t dims, const std::string& where) {
  if (!value.is_object()) {
    throw InvalidArgument(std::format("{} must be an object", where));
  }
  for (const auto& [key, unused] : value.items()) {
    if (key != "id" && key != "vector" && key != "tags") {
      throw InvalidArgument(std::format("{}: unknown field '{}'", where, key));
    }
  }
  Point point{
      .id = read_id(required(value, "id", where + "."), where + ".id"),
      .vector = read_vector(required(value, "vector", where + "."), dims, where + ".vector"),
      .tags = {}};
  if (const auto tags = value.find("tags"); tags != value.end()) {
    for (Condition& condition : read_filter(*tags, where + ".tags")) {
      for (TagValue& one : condition.any_of) {
        point.tags.push_back({.key = condition.key, .value = std::move(one)});
      }
    }
  }
  return point;
}

/// The array in the only field of `body`, with 1 to limits.batch elements.
json read_batch(std::string_view body, const char* field, const Limits& limits) {
  json object = read_object(body, limits, {field});
  json& items = object[field];  // null if it is missing
  if (!items.is_array()) {
    throw InvalidArgument(std::format("{} must be an array", field));
  }
  if (items.empty() || items.size() > limits.batch) {
    throw InvalidArgument(
        std::format("{} must have 1 to {} elements (got {})", field, limits.batch, items.size()));
  }
  return std::move(items);
}

std::string dump(const json& value) {
  // Messages can quote bytes of a request that aren't UTF-8.
  return value.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool name_character(char c) noexcept {
  return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

}  // namespace

IndexParams read_params(std::string_view body, const Limits& limits) {
  const json object =
      read_object(body, limits, {"dims", "capacity", "metric", "m", "ef_construction"});
  IndexParams p;
  p.dims = read_size(required(object, "dims"), "dims", 1, limits.dims);
  constexpr std::size_t max_capacity = std::numeric_limits<std::uint32_t>::max() - 1;
  p.capacity = read_size(required(object, "capacity"), "capacity", 1, max_capacity);
  if (const auto m = object.find("m"); m != object.end()) {
    p.m = read_size(*m, "m", 2, 1024);
  }
  if (const auto ef = object.find("ef_construction"); ef != object.end()) {
    p.ef_construction = read_size(*ef, "ef_construction", 1, limits.ef);
  }
  if (const auto metric = object.find("metric"); metric != object.end()) {
    if (*metric == "l2") {
      p.metric = Metric::l2;
    } else if (*metric == "ip") {
      p.metric = Metric::inner_product;
    } else if (*metric == "cosine") {
      p.metric = Metric::cosine;
    } else {
      throw InvalidArgument("metric must be 'l2', 'ip' or 'cosine'");
    }
  }
  return p;
}

Upsert read_points(std::string_view body, std::size_t dims, const Limits& limits) {
  const json items = read_batch(body, "points", limits);
  Upsert points;
  points.reserve(items.size());
  for (const json& item : items) {
    points.push_back(read_point(item, dims, std::format("points[{}]", points.size())));
  }
  return points;
}

Remove read_ids(std::string_view body, const Limits& limits) {
  const json items = read_batch(body, "ids", limits);
  Remove ids;
  ids.reserve(items.size());
  for (const json& item : items) {
    ids.push_back(read_id(item, std::format("ids[{}]", ids.size())));
  }
  return ids;
}

SearchRequest read_search(std::string_view body, std::size_t dims, const Limits& limits) {
  const json object = read_object(body, limits, {"vector", "k", "ef", "filter"});
  SearchRequest request;
  request.vector = read_vector(required(object, "vector"), dims, "vector");
  if (const auto k = object.find("k"); k != object.end()) {
    request.k = read_size(*k, "k", 1, limits.k);
  }
  if (const auto ef = object.find("ef"); ef != object.end()) {
    request.ef = read_size(*ef, "ef", 1, limits.ef);
  }
  request.ef = std::max(request.ef, request.k);
  if (const auto filter = object.find("filter"); filter != object.end()) {
    request.filter = read_filter(*filter, "filter");
  }
  return request;
}

std::string results_json(std::span<const Neighbor> neighbors) {
  json results = json::array();
  for (const Neighbor& n : neighbors) {
    results.push_back({{"id", n.label}, {"distance", n.distance}});
  }
  return dump({{"results", std::move(results)}});
}

std::string error_json(const ApiError& error, std::string_view request_id) {
  return dump(
      {{"error", {{"code", error.code}, {"message", error.message}}}, {"request_id", request_id}});
}

ApiError api_error(const std::exception_ptr& exception) {
  try {
    std::rethrow_exception(exception);
  } catch (const RequestError& e) {
    return e.error();
  } catch (const InvalidArgument& e) {
    return {.status = 400, .code = "invalid_request", .message = e.what()};
  } catch (const Unavailable& e) {
    return {.status = 503, .code = "compacting", .message = e.what(), .retry_later = true};
  } catch (const WritesStopped& e) {
    return {.status = 503, .code = "writes_stopped", .message = e.what()};
  } catch (const CollectionFull& e) {
    return {.status = 507, .code = "collection_full", .message = e.what()};
  } catch (const IoError& e) {
    return {.status = 507, .code = "storage_failed", .message = e.what()};
  } catch (...) {
    return {.status = 500, .code = "internal", .message = "internal error; see the server's log"};
  }
}

bool valid_name(std::string_view name) {
  return !name.empty() && name.size() <= 64 && name.front() != '_' && name.front() != '-' &&
         std::ranges::all_of(name, name_character);
}

bool valid_target(std::string_view target) {
  constexpr std::string_view prefix = "/collections/";
  if (!target.starts_with(prefix)) {
    return true;
  }
  target.remove_prefix(prefix.size());
  return !target.empty() && target.front() != '/' && target.back() != '/' &&
         target.find("//") == std::string_view::npos &&
         std::ranges::all_of(target, [](char c) noexcept { return c == '/' || name_character(c); });
}

}  // namespace vindex::server
