#include "metrics.hpp"

#include <algorithm>
#include <format>
#include <iterator>
#include <memory>
#include <nlohmann/json.hpp>
#include <vector>

#include "collection.hpp"

namespace vindex::server {

namespace {

double seconds(std::chrono::nanoseconds duration) {
  return std::chrono::duration<double>(duration).count();
}

void header(std::string& out, std::string_view name, std::string_view type, std::string_view help) {
  std::format_to(std::back_inserter(out), "# HELP {} {}\n# TYPE {} {}\n", name, help, name, type);
}

nlohmann::json line(std::string_view level) {
  const auto now = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
  const auto day = std::chrono::floor<std::chrono::days>(now);
  const std::chrono::year_month_day date(day);
  const std::chrono::hh_mm_ss time(now - day);
  return {{"time",
           std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z", static_cast<int>(date.year()),
                       static_cast<unsigned>(date.month()), static_cast<unsigned>(date.day()),
                       time.hours().count(), time.minutes().count(), time.seconds().count(),
                       time.subseconds().count())},
          {"level", level}};
}

std::string dump(const nlohmann::json& object) {
  return object.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

}  // namespace

const std::array<double, Metrics::buckets> Metrics::second_bounds{
    0.0001, 0.00025, 0.0005, 0.001, 0.0025, 0.005, 0.01, 0.05, 0.1, 0.5, 1, 10};
const std::array<double, Metrics::buckets> Metrics::node_bounds{
    10, 25, 50, 100, 200, 400, 800, 1600, 3200, 6400, 12800, 51200};

void Metrics::Histogram::add(double value, const std::array<double, buckets>& bounds) {
  for (std::size_t i = 0; i < buckets; ++i) {
    counts.at(i) += value <= bounds.at(i) ? 1U : 0U;
  }
  ++count;
  sum += value;
}

void Metrics::answered(const RequestRecord& request) {
  const std::scoped_lock lock(mutex_);
  ++requests_[{std::string(request.route), request.status}];
}

void Metrics::searched(const std::string& collection, std::chrono::nanoseconds duration,
                       std::size_t visited_nodes) {
  const std::scoped_lock lock(mutex_);
  PerCollection& c = collections_[collection];
  c.search_seconds.add(seconds(duration), second_bounds);
  c.visited_nodes.add(static_cast<double>(visited_nodes), node_bounds);
}

void Metrics::upserted(const std::string& collection, std::size_t points) {
  const std::scoped_lock lock(mutex_);
  collections_[collection].upserted += points;
}

void Metrics::synced(const std::string& collection, std::chrono::nanoseconds duration) {
  const std::scoped_lock lock(mutex_);
  collections_[collection].sync_seconds.add(seconds(duration), second_bounds);
}

void Metrics::took_snapshot(const std::string& collection, std::chrono::nanoseconds duration) {
  const std::scoped_lock lock(mutex_);
  collections_[collection].snapshot_seconds.add(seconds(duration), second_bounds);
}

void Metrics::upload_failed(const std::string& collection) {
  const std::scoped_lock lock(mutex_);
  ++collections_[collection].upload_failures;
}

void Metrics::write(std::string& out, std::string_view name, std::string_view help,
                    const std::map<std::string, PerCollection>& all,
                    Histogram PerCollection::* which, const std::array<double, buckets>& bounds) {
  header(out, name, "histogram", help);
  const auto end = std::back_inserter(out);
  for (const auto& [collection, values] : all) {
    const Histogram& h = values.*which;
    for (std::size_t i = 0; i < buckets; ++i) {
      std::format_to(end, "{}_bucket{{collection=\"{}\",le=\"{}\"}} {}\n", name, collection,
                     bounds.at(i), h.counts.at(i));
    }
    std::format_to(end, "{}_bucket{{collection=\"{}\",le=\"+Inf\"}} {}\n", name, collection,
                   h.count);
    std::format_to(end, "{}_sum{{collection=\"{}\"}} {}\n", name, collection, h.sum);
    std::format_to(end, "{}_count{{collection=\"{}\"}} {}\n", name, collection, h.count);
  }
}

std::string Metrics::text(const Collections& collections) const {
  struct State {
    CollectionStats stats;
    IndexMemory memory;
  };
  std::map<std::string, State> states;
  for (const auto& [name, collection] : collections.all()) {
    states.emplace(name, State{.stats = collection->stats(), .memory = collection->memory()});
  }
  std::map<std::string, PerCollection> counted;
  std::map<std::pair<std::string, int>, std::uint64_t> requests;
  {
    const std::scoped_lock lock(mutex_);
    counted = collections_;
    requests = requests_;
  }
  for (const auto& [name, state] : states) {
    counted.try_emplace(name);  // so that a collection without requests has its zeros
  }

  std::string out;
  const auto end = std::back_inserter(out);
  header(out, "vindex_http_requests_total", "counter", "Answered HTTP requests.");
  for (const auto& [key, count] : requests) {
    std::format_to(end, "vindex_http_requests_total{{route=\"{}\",status=\"{}\"}} {}\n", key.first,
                   key.second, count);
  }
  write(out, "vindex_search_seconds", "Time in the index per search, without HTTP and JSON.",
        counted, &PerCollection::search_seconds, second_bounds);
  write(out, "vindex_search_visited_nodes", "Vectors compared with the query, per search.", counted,
        &PerCollection::visited_nodes, node_bounds);
  write(out, "vindex_wal_fsync_seconds", "Time per sync of the log.", counted,
        &PerCollection::sync_seconds, second_bounds);
  write(out, "vindex_snapshot_seconds", "Time per snapshot.", counted,
        &PerCollection::snapshot_seconds, second_bounds);
  header(out, "vindex_upsert_total", "counter", "Points that were upserted.");
  for (const auto& [name, values] : counted) {
    std::format_to(end, "vindex_upsert_total{{collection=\"{}\"}} {}\n", name, values.upserted);
  }
  header(out, "vindex_upload_failures_total", "counter", "Failed uploads of snapshots.");
  for (const auto& [name, values] : counted) {
    std::format_to(end, "vindex_upload_failures_total{{collection=\"{}\"}} {}\n", name,
                   values.upload_failures);
  }
  header(out, "vindex_points", "gauge", "Points in the collection.");
  for (const auto& [name, state] : states) {
    std::format_to(end, "vindex_points{{collection=\"{}\"}} {}\n", name, state.stats.size);
  }
  header(out, "vindex_tombstone_ratio", "gauge", "Part of the stored vectors that is removed.");
  for (const auto& [name, state] : states) {
    const std::size_t stored = std::max<std::size_t>(1, state.stats.size + state.stats.removed);
    std::format_to(end, "vindex_tombstone_ratio{{collection=\"{}\"}} {}\n", name,
                   static_cast<double>(state.stats.removed) / static_cast<double>(stored));
  }
  header(out, "vindex_memory_bytes", "gauge", "Memory of the index's main parts.");
  for (const auto& [name, state] : states) {
    std::format_to(end, "vindex_memory_bytes{{collection=\"{}\",kind=\"vectors\"}} {}\n", name,
                   state.memory.f32_heap_bytes);
    std::format_to(end, "vindex_memory_bytes{{collection=\"{}\",kind=\"links\"}} {}\n", name,
                   state.memory.link_bytes);
  }
  header(out, "vindex_writes_stopped", "gauge",
         "1 if the collection refuses writes until the server restarts.");
  for (const auto& [name, state] : states) {
    std::format_to(end, "vindex_writes_stopped{{collection=\"{}\"}} {}\n", name,
                   state.stats.stopped.empty() ? 0 : 1);
  }
  header(out, "vindex_collections_unavailable", "gauge", "Collections that couldn't be opened.");
  std::format_to(end, "vindex_collections_unavailable {}\n", collections.unavailable());
  return out;
}

std::string event_line(std::string_view level, std::string_view message,
                       std::string_view collection) {
  nlohmann::json object = line(level);
  object["message"] = message;
  if (!collection.empty()) {
    object["collection"] = collection;
  }
  return dump(object);
}

std::string request_line(const RequestRecord& request) {
  nlohmann::json object = line(request.status >= 500 ? "error" : "info");
  object["request_id"] = request.id;
  object["route"] = request.route;
  object["method"] = request.method;
  object["status"] = request.status;
  object["ms"] = std::chrono::duration<double, std::milli>(request.duration).count();
  return dump(object);
}

}  // namespace vindex::server
