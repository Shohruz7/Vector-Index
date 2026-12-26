#pragma once

// The server's settings, all from VINDEX_* environment variables (ADR 0016), and the tokens.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>

#include "api.hpp"
#include "collection.hpp"

namespace vindex::server {

struct Settings {
  std::filesystem::path data;  // VINDEX_DATA, required: one directory per collection
  std::string host = "127.0.0.1";
  std::uint16_t port = 8080;  // VINDEX_LISTEN=host:port; 0 takes a free one
  std::string read_token;     // VINDEX_READ_TOKEN and VINDEX_WRITE_TOKEN, required
  std::string write_token;
  std::size_t max_memory = std::size_t{4} << 30U;  // VINDEX_MAX_MEMORY, in bytes
  std::size_t threads = 80;                        // VINDEX_THREADS: connections at once
  std::size_t searches = 1;  // VINDEX_SEARCHES: running at once; default: the number of cores
  std::string s3_url;        // VINDEX_S3_URL=s3://bucket/prefix; "": no copies
  /// VINDEX_DURABILITY=durable|fast, VINDEX_GROUP_WAIT_MS, VINDEX_SYNC_INTERVAL_MS,
  /// VINDEX_SNAPSHOT_POINTS, VINDEX_COMPACT_THREADS
  CollectionOptions collection;
  Limits limits;
};

/// `environment` may hold other variables too. Throws InvalidArgument, naming the variable, if one
/// is missing or wrong, or starts with VINDEX_ and isn't known. Never quotes a token.
[[nodiscard]] Settings read_settings(const std::map<std::string, std::string>& environment);

enum class Access : std::uint8_t { none, read, write };

/// What an Authorization header allows. How long this takes doesn't depend on where a wrong token
/// differs.
[[nodiscard]] Access access_of(std::string_view authorization, const Settings& settings);

}  // namespace vindex::server
