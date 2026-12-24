#pragma once

// The bindings' worker loop. No Python in it, so GoogleTest can run it under TSan.

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <exception>
#include <thread>
#include <vector>

namespace vindex::python {

/// Calls work(i) once for each i in [0, n), from min(threads, n) threads including the caller.
/// After the first exception no new i is started; it is rethrown here after every thread joins.
template <class Work>
void parallel_for(std::size_t n, std::size_t threads, const Work& work) {
  std::atomic<std::size_t> next = 0;
  std::atomic<bool> failed = false;
  std::exception_ptr error;  // written by the one worker that sets `failed` first
  const auto fail = [&] {
    if (!failed.exchange(true)) {
      error = std::current_exception();
    }
  };
  const auto run = [&] {
    try {
      for (std::size_t i = next++; i < n && !failed; i = next++) {
        work(i);
      }
    } catch (...) {
      fail();
    }
  };
  {
    std::vector<std::jthread> pool;
    try {
      for (std::size_t t = 1; t < std::min(threads, n); ++t) {
        pool.emplace_back(run);
      }
    } catch (...) {  // could not start a thread: stop the others and report that
      fail();
    }
    run();  // this thread is the last worker
  }  // jthreads join here
  if (error) {
    std::rethrow_exception(error);
  }
}

}  // namespace vindex::python
