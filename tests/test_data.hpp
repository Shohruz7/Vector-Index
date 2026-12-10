#pragma once

// Dataset location for tests that use real data.
// $VINDEX_DATA_DIR, else <repo>/data (fetched by `make data` or `scripts/fetch_data.sh siftsmall`).
// Missing data skips the test, unless VINDEX_REQUIRE_DATA=1 (set in CI), in which case it fails.

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace vindex::test {

inline std::filesystem::path data_dir() {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): read once, before any threads start
  const char* env = std::getenv("VINDEX_DATA_DIR");
  return env != nullptr ? std::filesystem::path(env)
                        : std::filesystem::path(VINDEX_SOURCE_DIR) / "data";
}

inline bool data_required() {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): read once, before any threads start
  const char* env = std::getenv("VINDEX_REQUIRE_DATA");
  return env != nullptr && std::string_view(env) == "1";
}

/// If `file` is missing: records a test failure when VINDEX_REQUIRE_DATA=1, and returns the reason
/// to skip. Usage: `if (const auto why = missing_data(f)) { GTEST_SKIP() << *why; }`. gtest reports
/// a test that both failed and skipped as failed.
inline std::optional<std::string> missing_data(const std::filesystem::path& file) {
  if (std::filesystem::exists(file)) {
    return std::nullopt;
  }
  if (data_required()) {
    ADD_FAILURE() << file << " not found and VINDEX_REQUIRE_DATA=1";
  }
  return file.string() + " not found (run `make data`)";
}

}  // namespace vindex::test
