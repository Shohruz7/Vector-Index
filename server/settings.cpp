#include "settings.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <format>
#include <limits>
#include <system_error>
#include <thread>

#include "vindex/error.hpp"

namespace vindex::server {

namespace {

constexpr std::size_t min_token = 16;

std::uint64_t to_number(const std::string& name, std::string_view text, std::uint64_t min,
                        std::uint64_t max) {
  std::uint64_t value = 0;
  const auto [end, error] = std::from_chars(text.begin(), text.end(), value);
  if (error != std::errc() || end != text.end() || value < min || value > max) {
    throw InvalidArgument(std::format("{} must be a whole number from {} to {}", name, min, max));
  }
  return value;
}

void set_listen(Settings& settings, const std::string& text) {
  const std::size_t colon = text.rfind(':');
  if (colon == std::string::npos || colon == 0) {
    throw InvalidArgument("VINDEX_LISTEN must be <host>:<port>");
  }
  settings.host = text.substr(0, colon);
  settings.port = static_cast<std::uint16_t>(to_number("VINDEX_LISTEN: the port",
                                                       std::string_view(text).substr(colon + 1), 0,
                                                       std::numeric_limits<std::uint16_t>::max()));
}

void set_s3_url(Settings& settings, std::string text) {
  while (text.ends_with('/')) {
    text.pop_back();
  }
  if (!text.starts_with("s3://") || text.size() == std::string_view("s3://").size()) {
    throw InvalidArgument("VINDEX_S3_URL must be s3://<bucket> or s3://<bucket>/<prefix>");
  }
  settings.s3_url = std::move(text);
}

void set_durability(Settings& settings, const std::string& text) {
  if (text != "durable" && text != "fast") {
    throw InvalidArgument("VINDEX_DURABILITY must be 'durable' or 'fast'");
  }
  settings.collection.mode = text == "fast" ? Durability::fast : Durability::durable;
}

/// Characters that can be sent in a header, without spaces.
void check_token(const char* name, const std::string& token) {
  if (token.size() < min_token ||
      !std::ranges::all_of(token, [](char c) noexcept { return c > ' ' && c <= '~'; })) {
    throw InvalidArgument(
        std::format("{} must be set to at least {} printable ASCII characters without spaces", name,
                    min_token));
  }
}

bool same_token(std::string_view given, std::string_view expected) {
  // Every character of `given` is looked at, whatever the result. Only its length shows.
  unsigned different = given.size() == expected.size() ? 0U : 1U;
  for (std::size_t i = 0; i < given.size(); ++i) {
    different |= static_cast<unsigned>(static_cast<unsigned char>(given[i]) ^
                                       static_cast<unsigned char>(expected[i % expected.size()]));
  }
  return different == 0;
}

}  // namespace

Settings read_settings(const std::map<std::string, std::string>& environment) {
  using std::chrono::milliseconds;
  constexpr std::uint64_t day_ms = 86'400'000;
  Settings s;
  s.searches = std::max(1U, std::thread::hardware_concurrency());
  for (const auto& [name, value] : environment) {
    if (!name.starts_with("VINDEX_") || name == "VINDEX_KERNEL" || name == "VINDEX_FORCE_SCALAR") {
      continue;  // the library reads those two itself
    }
    if (name == "VINDEX_DATA") {
      s.data = value;
    } else if (name == "VINDEX_LISTEN") {
      set_listen(s, value);
    } else if (name == "VINDEX_READ_TOKEN") {
      s.read_token = value;
    } else if (name == "VINDEX_WRITE_TOKEN") {
      s.write_token = value;
    } else if (name == "VINDEX_MAX_MEMORY") {
      s.max_memory = to_number(name, value, 1, std::numeric_limits<std::uint64_t>::max());
    } else if (name == "VINDEX_THREADS") {
      s.threads = to_number(name, value, 1, 4096);
    } else if (name == "VINDEX_SEARCHES") {
      s.searches = to_number(name, value, 1, 4096);
    } else if (name == "VINDEX_S3_URL") {
      set_s3_url(s, value);
    } else if (name == "VINDEX_DURABILITY") {
      set_durability(s, value);
    } else if (name == "VINDEX_GROUP_WAIT_MS") {
      s.collection.group_wait = milliseconds(to_number(name, value, 0, 1000));
    } else if (name == "VINDEX_SYNC_INTERVAL_MS") {
      s.collection.sync_interval = milliseconds(to_number(name, value, 1, day_ms));
    } else if (name == "VINDEX_SNAPSHOT_POINTS") {
      s.collection.snapshot_points =
          to_number(name, value, 1, std::numeric_limits<std::uint64_t>::max());
    } else if (name == "VINDEX_COMPACT_THREADS") {
      s.collection.compact_threads = to_number(name, value, 1, 1024);
    } else {
      throw InvalidArgument(std::format("unknown setting {}", name));
    }
  }
  if (s.data.empty()) {
    throw InvalidArgument("VINDEX_DATA must be set to the data directory");
  }
  check_token("VINDEX_READ_TOKEN", s.read_token);
  check_token("VINDEX_WRITE_TOKEN", s.write_token);
  if (s.read_token == s.write_token) {
    throw InvalidArgument("VINDEX_READ_TOKEN and VINDEX_WRITE_TOKEN must differ");
  }
  return s;
}

Access access_of(std::string_view authorization, const Settings& settings) {
  constexpr std::string_view scheme = "Bearer ";
  if (!authorization.starts_with(scheme)) {
    return Access::none;
  }
  const std::string_view token = authorization.substr(scheme.size());
  // Both, always.
  const bool write = same_token(token, settings.write_token);
  const bool read = same_token(token, settings.read_token);
  if (write) {
    return Access::write;
  }
  return read ? Access::read : Access::none;
}

}  // namespace vindex::server
