#pragma once

// What the process that gets killed writes (crash_writer.cpp). The test that kills it computes the
// same requests, so only their numbers have to be reported (collection_crash_test.cpp).

#include <cstddef>
#include <cstdint>
#include <random>
#include <utility>

#include "vindex/index.hpp"
#include "wal_format.hpp"

namespace vindex::test {

inline constexpr std::uint64_t crash_writers = 4;
inline constexpr std::uint64_t crash_ids = 100;  // per writer; no two writers share one
inline constexpr IndexParams crash_params{
    .dims = 4, .m = 6, .ef_construction = 40, .capacity = 600};

/// Request number `n` of a writer: 1 to 8 points, or now and then a removal.
inline server::Request crash_request(std::uint64_t seed, std::uint64_t writer, std::uint64_t n) {
  std::seed_seq mix{static_cast<unsigned>(seed), static_cast<unsigned>(writer),
                    static_cast<unsigned>(n)};
  std::mt19937 rng(mix);
  const std::size_t count = 1 + (rng() % 8);
  const auto id = [&] { return (writer * crash_ids) + (rng() % crash_ids); };
  if (rng() % 4 == 0) {
    server::Remove ids(count);
    for (std::uint64_t& i : ids) {
      i = id();
    }
    return ids;
  }
  server::Upsert points(count);
  for (server::Point& p : points) {
    p.id = id();
    for (std::size_t d = 0; d < crash_params.dims; ++d) {
      p.vector.push_back(static_cast<float>(rng() % 1000));  // so distances are exact
    }
  }
  return points;
}

}  // namespace vindex::test
