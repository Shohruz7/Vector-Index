#pragma once

#include <condition_variable>
#include <cstddef>
#include <list>
#include <mutex>

namespace vindex::server {

/// Like std::counting_semaphore, but first come, first served. That one has no order: a thread that
/// just released it can take it again before those that wait, which then wait very long under load.
class FairSemaphore {
 public:
  explicit FairSemaphore(std::size_t free) : free_(free) {}

  void acquire() {
    std::unique_lock lock(mutex_);
    if (free_ > 0) {  // then nobody waits, because release() hands over directly
      --free_;
      return;
    }
    const auto me = waiting_.emplace(waiting_.end());
    me->wake.wait(lock, [&] { return me->called; });
    called_.erase(me);  // release() moved it there
  }

  void release() {
    const std::scoped_lock lock(mutex_);
    if (waiting_.empty()) {
      ++free_;
      return;
    }
    called_.splice(called_.end(), waiting_, waiting_.begin());
    called_.back().called = true;
    called_.back().wake.notify_one();  // under the lock: the waiter deletes it afterwards
  }

  /// Threads whose turn hasn't come.
  [[nodiscard]] std::size_t waiting() const {
    const std::scoped_lock lock(mutex_);
    return waiting_.size();
  }

 private:
  struct Waiter {
    std::condition_variable wake;
    bool called = false;
  };

  mutable std::mutex mutex_;
  std::size_t free_;
  std::list<Waiter> waiting_;  // in order of arrival
  std::list<Waiter> called_;   // has its turn, but hasn't woken up yet
};

}  // namespace vindex::server
