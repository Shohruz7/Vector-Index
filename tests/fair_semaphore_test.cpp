#include "fair_semaphore.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <mutex>
#include <thread>
#include <vector>

namespace {

using vindex::server::FairSemaphore;

void wait_for_waiting(const FairSemaphore& s, std::size_t n) {
  while (s.waiting() != n) {
    std::this_thread::yield();
  }
}

TEST(FairSemaphore, ServesInOrderOfArrival) {
  FairSemaphore s(1);
  s.acquire();
  std::mutex mutex;
  std::vector<int> order;
  const auto take = [&](int who) {
    s.acquire();
    {
      const std::scoped_lock lock(mutex);
      order.push_back(who);
    }
    s.release();
  };
  {
    std::vector<std::jthread> threads;
    threads.reserve(8);
    for (int i = 0; i < 8; ++i) {
      threads.emplace_back(take, i);
      wait_for_waiting(s, static_cast<std::size_t>(i) + 1);
    }
    s.release();
    take(8);  // released it just now, and still comes last
  }
  EXPECT_EQ(order, (std::vector{0, 1, 2, 3, 4, 5, 6, 7, 8}));
}

TEST(FairSemaphore, NeverLetsInMoreThanItsNumber) {
  FairSemaphore s(3);
  std::atomic<int> inside = 0;
  std::atomic<int> most = 0;
  std::atomic<int> total = 0;
  {
    std::vector<std::jthread> threads;
    threads.reserve(12);
    for (int t = 0; t < 12; ++t) {
      threads.emplace_back([&] {
        for (int i = 0; i < 500; ++i) {
          s.acquire();
          const int now = ++inside;
          int seen = most;
          while (now > seen && !most.compare_exchange_weak(seen, now)) {
          }
          std::this_thread::yield();
          --inside;
          ++total;
          s.release();
        }
      });
    }
  }
  EXPECT_LE(most, 3);
  EXPECT_EQ(total, 12 * 500);
  for (int i = 0; i < 3; ++i) {
    s.acquire();  // all three are free again
  }
  EXPECT_EQ(s.waiting(), 0U);
}

}  // namespace
