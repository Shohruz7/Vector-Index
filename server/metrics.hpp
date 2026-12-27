#pragma once

// Counts and times for GET /metrics, in Prometheus' text format, and the lines of the server's log
// (ADR 0016).

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include "collections.hpp"

namespace vindex::server {

/// One answered request, for logs and metrics.
struct RequestRecord {
  std::string id;           // also sent as X-Request-Id
  std::string_view route;   // route_name()
  std::string_view method;  // "other" if it is none that the server knows
  int status = 0;
  std::chrono::nanoseconds duration{0};
};

/// Any number of threads may use it at once.
class Metrics {
 public:
  void answered(const RequestRecord& request);
  void searched(const std::string& collection, std::chrono::nanoseconds duration,
                std::size_t visited_nodes);
  void upserted(const std::string& collection, std::size_t points);
  void synced(const std::string& collection, std::chrono::nanoseconds duration);
  void took_snapshot(const std::string& collection, std::chrono::nanoseconds duration);
  void upload_failed(const std::string& collection);

  /// Everything counted so far, and the present state of `collections`.
  [[nodiscard]] std::string text(const Collections& collections) const;

 private:
  static constexpr std::size_t buckets = 12;
  struct Histogram {
    std::array<std::uint64_t, buckets> counts{};  // of values up to each bound
    std::uint64_t count = 0;
    double sum = 0;
    void add(double value, const std::array<double, buckets>& bounds);
  };
  struct PerCollection {
    Histogram search_seconds;
    Histogram visited_nodes;
    Histogram sync_seconds;
    Histogram snapshot_seconds;
    std::uint64_t upserted = 0;
    std::uint64_t upload_failures = 0;
  };
  static const std::array<double, buckets> second_bounds;
  static const std::array<double, buckets> node_bounds;
  static void write(std::string& out, std::string_view name, std::string_view help,
                    const std::map<std::string, PerCollection>& all,
                    Histogram PerCollection::* which, const std::array<double, buckets>& bounds);

  mutable std::mutex mutex_;
  std::map<std::string, PerCollection> collections_;
  std::map<std::pair<std::string, int>, std::uint64_t> requests_;  // by route and status
};

/// One JSON object, without a line break. `collection` is left out if it is empty.
[[nodiscard]] std::string event_line(std::string_view level, std::string_view message,
                                     std::string_view collection = {});
[[nodiscard]] std::string request_line(const RequestRecord& request);

}  // namespace vindex::server
