// libFuzzer target for the bodies of HTTP requests (ADR 0016). Each input goes to all four readers.
// Sanitizers are the oracle, and whatever was accepted must be within the limits.
//
// Seeds: fuzz/request_seeds/. To run it, see .github/workflows/nightly.yml. In normal builds,
// fuzz/replay_main.cpp runs the seeds through this function as a test.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string>
#include <vector>

#include "api.hpp"
#include "vindex/error.hpp"
#include "vindex/index.hpp"

namespace {

using vindex::server::Limits;

constexpr std::size_t dims = 2;  // of the seeds
constexpr Limits limits;

void check(bool holds) {
  if (!holds) {
    std::abort();
  }
}

void check_vector(const std::vector<float>& vector) {
  check(vector.size() == dims);
  for (const float x : vector) {
    check(std::isfinite(x));
  }
}

template <class Read>
void read(const Read& read_and_check) {
  try {
    read_and_check();
  } catch (const vindex::InvalidArgument&) {  // the expected answer to a bad body
    return;
  }
}

}  // namespace

// NOLINTNEXTLINE(readability-identifier-naming): libFuzzer's name
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);
// NOLINTNEXTLINE(readability-identifier-naming): libFuzzer's name
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const std::span<const std::uint8_t> input(data, size);
  const std::string body(input.begin(), input.end());
  read([&] {
    const auto p = vindex::server::read_params(body, limits);
    check(p.dims >= 1 && p.dims <= limits.dims && p.m >= 2 && p.capacity >= 1);
  });
  read([&] {
    for (const auto& point : vindex::server::read_points(body, dims, limits)) {
      check_vector(point.vector);
      check(point.id != vindex::no_label);
    }
  });
  read([&] {
    const auto ids = vindex::server::read_ids(body, limits);
    check(!ids.empty() && ids.size() <= limits.batch);
  });
  read([&] {
    const auto search = vindex::server::read_search(body, dims, limits);
    check_vector(search.vector);
    check(search.k >= 1 && search.k <= search.ef && search.ef <= limits.ef);
  });
  (void)vindex::server::valid_target(body);
  return 0;
}
