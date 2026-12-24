// The Python bindings' worker loop (python/src/parallel_for.hpp), tested here so it runs under
// ASan and TSan.
#include "parallel_for.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <thread>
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

TEST(ParallelFor, RunsWorkOnSeveralThreadsAtOnce) {
  std::atomic<int> started = 0;
  std::atomic<int> met = 0;
  // Each item waits for the other: with one thread the first would time out alone.
  parallel_for(2, 2, [&](std::size_t) {
    ++started;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (started < 2 && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    met += static_cast<int>(started == 2);
  });
  EXPECT_EQ(met, 2);
}

TEST(ParallelFor, AnErrorStopsTheOtherThreadsFromStartingWork) {
  std::atomic<int> calls = 0;
  const auto work = [&](std::size_t i) {
    ++calls;
    if (i == 0) {
      throw std::runtime_error("row 0");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  };
  EXPECT_THROW(parallel_for(10000, 4, work), std::runtime_error);
  EXPECT_LT(calls, 10000);
}

}  // namespace
