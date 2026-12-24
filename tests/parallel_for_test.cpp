// The Python bindings' worker loop (python/src/parallel_for.hpp), tested here so it runs under
// ASan and TSan.
#include "parallel_for.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using vindex::python::parallel_for;

std::vector<int> run_counts(std::size_t n, std::size_t threads) {
  std::vector<std::atomic<int>> seen(n);
  parallel_for(n, threads, [&](std::size_t i) { ++seen.at(i); });
  return {seen.begin(), seen.end()};
}

TEST(ParallelFor, RunsEveryIndexExactlyOnce) {
  for (const std::size_t threads : {1U, 4U}) {
    EXPECT_EQ(run_counts(1000, threads), std::vector<int>(1000, 1)) << threads;
  }
}

TEST(ParallelFor, DoesNothingForNoWork) {
  parallel_for(0, 4, [](std::size_t) { FAIL(); });
}

TEST(ParallelFor, AcceptsMoreThreadsThanWork) {
  EXPECT_EQ(run_counts(3, 64), std::vector<int>(3, 1));
}

TEST(ParallelFor, RethrowsOnceAndStartsNoNewWork) {
  std::atomic<int> calls = 0;
  const auto work = [&](std::size_t i) {
    ++calls;
    if (i == 5) {
      throw std::runtime_error("row 5");
    }
  };
  EXPECT_THROW(parallel_for(1000, 1, work), std::runtime_error);
  EXPECT_EQ(calls, 6);
}

TEST(ParallelFor, RethrowsOneOfSeveralThreadsErrors) {
  const auto work = [](std::size_t i) { throw std::runtime_error(std::to_string(i)); };
  EXPECT_THROW(parallel_for(1000, 4, work), std::runtime_error);
}

}  // namespace
