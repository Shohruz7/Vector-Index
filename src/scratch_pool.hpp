#pragma once

// Reusable per-search scratch (ADR 0003), so any number of searches can run at once without each
// allocating (a visited array is 4 bytes per vector of capacity).

#include <cstddef>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace vindex {

/// Hands out objects built as T(size). borrow() is thread-safe and allocates only when every
/// object is already out, so the pool grows to the peak number of simultaneous borrowers.
/// A borrowed object holds whatever its last user left in it.
template <class T>
class ScratchPool {
  struct State {
    std::mutex mutex;
    std::vector<std::unique_ptr<T>> free;
    std::size_t created = 0;
  };

  struct GiveBack {
    State* state = nullptr;
    void operator()(T* item) const noexcept {
      std::unique_ptr<T> owned(item);
      try {
        const std::scoped_lock lock(state->mutex);
        state->free.push_back(std::move(owned));
      } catch (...) {
        owned = nullptr;  // not expected (borrow() reserved the slot); losing it is harmless
      }
    }
  };

 public:
  /// Returns its object to the pool when destroyed; must not outlive the pool.
  using Lease = std::unique_ptr<T, GiveBack>;

  explicit ScratchPool(std::size_t size) : size_(size), state_(std::make_unique<State>()) {}

  [[nodiscard]] Lease borrow() const {
    {
      const std::scoped_lock lock(state_->mutex);
      if (!state_->free.empty()) {
        std::unique_ptr<T> item = std::move(state_->free.back());
        state_->free.pop_back();
        return Lease(item.release(), GiveBack{state_.get()});
      }
      state_->free.reserve(state_->created + 1);
      ++state_->created;
    }
    // Built outside the lock: it may be megabytes. If it throws, one reserved slot goes unused.
    return Lease(std::make_unique<T>(size_).release(), GiveBack{state_.get()});
  }

 private:
  std::size_t size_;
  std::unique_ptr<State> state_;  // on the heap so that the owner stays movable
};

}  // namespace vindex
