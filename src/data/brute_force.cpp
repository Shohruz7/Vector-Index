#include "vindex/brute_force.hpp"

#include <algorithm>
#include <cmath>
#include <exception>
#include <format>
#include <limits>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include "distance/distance.hpp"
#include "vindex/error.hpp"

namespace vindex {

namespace {

// (distance, id), compared lexicographically: closer first, then smaller id.
using Candidate = std::pair<float, std::uint32_t>;

Matrix<float> normalized_copy(const Matrix<float>& m) {
  Matrix<float> out = m.clone();
  for (std::size_t i = 0; i < out.rows(); ++i) {
    distance::normalize(out.row(i));
  }
  return out;
}

// Exact k-NN for queries [first, last). Writes only rows [first, last) of `out`.
void search_range(const Matrix<float>& base, const Matrix<float>& queries, std::size_t k,
                  Metric metric, std::size_t first, std::size_t last, KnnResult& out) {
  std::vector<Candidate> heap;  // max-heap of the best k so far; front() is the worst kept
  heap.reserve(k);
  for (std::size_t q = first; q < last; ++q) {
    heap.clear();
    const std::span<const float> query = queries.row(q);
    for (std::size_t j = 0; j < base.rows(); ++j) {
      float d = distance::distance(metric, query, base.row(j));
      if (std::isnan(d)) {
        d = std::numeric_limits<float>::infinity();  // keep a strict weak ordering
      }
      const Candidate c{d, static_cast<std::uint32_t>(j)};
      if (heap.size() < k) {
        heap.push_back(c);
        std::ranges::push_heap(heap);
      } else if (c < heap.front()) {
        std::ranges::pop_heap(heap);
        heap.back() = c;
        std::ranges::push_heap(heap);
      }
    }
    std::ranges::sort_heap(heap);  // ascending (distance, id)
    const std::span<std::uint32_t> ids = out.ids.row(q);
    const std::span<float> dists = out.distances.row(q);
    for (std::size_t i = 0; i < k; ++i) {
      dists[i] = heap[i].first;
      ids[i] = heap[i].second;
    }
  }
}

}  // namespace

KnnResult brute_force_knn(const Matrix<float>& base, const Matrix<float>& queries, std::size_t k,
                          Metric metric, std::size_t threads) {
  if (threads == 0) {
    throw InvalidArgument("brute_force_knn: threads must be >= 1");
  }
  if (k == 0) {
    throw InvalidArgument("brute_force_knn: k must be >= 1");
  }
  if (k > base.rows()) {
    throw InvalidArgument(
        std::format("brute_force_knn: k = {} exceeds the {} base vectors", k, base.rows()));
  }
  if (base.rows() > std::numeric_limits<std::uint32_t>::max()) {
    throw InvalidArgument(
        std::format("brute_force_knn: {} base vectors exceed the 32-bit id space", base.rows()));
  }
  if (!queries.empty() && queries.dims() != base.dims()) {
    throw InvalidArgument(
        std::format("brute_force_knn: query dims {} != base dims {}", queries.dims(), base.dims()));
  }

  KnnResult out{.ids = Matrix<std::uint32_t>(queries.rows(), k),
                .distances = Matrix<float>(queries.rows(), k)};
  if (queries.empty()) {
    return out;
  }

  // Cosine: normalise once up front, then it's 1 - dot.
  Matrix<float> base_norm;
  Matrix<float> queries_norm;
  if (metric == Metric::cosine) {
    base_norm = normalized_copy(base);
    queries_norm = normalized_copy(queries);
  }
  const Matrix<float>& b = metric == Metric::cosine ? base_norm : base;
  const Matrix<float>& q = metric == Metric::cosine ? queries_norm : queries;

  const std::size_t n = q.rows();
  const std::size_t workers = std::min(threads, n);
  if (workers == 1) {
    search_range(b, q, k, metric, 0, n, out);
    return out;
  }

  // Each worker owns a contiguous, disjoint block of output rows: no shared mutable state.
  // Exceptions are carried back through exception_ptr and rethrown after every worker joined.
  const std::size_t chunk = (n + workers - 1) / workers;
  std::vector<std::exception_ptr> errors(workers);
  {
    std::vector<std::jthread> pool;
    pool.reserve(workers);
    for (std::size_t w = 0; w < workers; ++w) {
      const std::size_t first = w * chunk;
      const std::size_t last = std::min(n, first + chunk);
      if (first >= last) {
        break;
      }
      pool.emplace_back([&, w, first, last] {
        try {
          search_range(b, q, k, metric, first, last, out);
        } catch (...) {
          errors[w] = std::current_exception();
        }
      });
    }
  }  // jthreads join here
  for (const std::exception_ptr& e : errors) {
    if (e) {
      std::rethrow_exception(e);
    }
  }
  return out;
}

}  // namespace vindex
