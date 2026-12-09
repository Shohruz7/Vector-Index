#include "vindex/recall.hpp"

#include <algorithm>
#include <format>
#include <iterator>
#include <vector>

#include "vindex/error.hpp"

namespace vindex {

double recall_at_k(const Matrix<std::uint32_t>& results, const Matrix<std::uint32_t>& ground_truth,
                   std::size_t k) {
  if (k == 0) {
    throw InvalidArgument("recall_at_k: k must be >= 1");
  }
  if (ground_truth.empty()) {
    throw InvalidArgument("recall_at_k: ground truth is empty");
  }
  if (results.rows() != ground_truth.rows()) {
    throw InvalidArgument(std::format("recall_at_k: {} result rows but {} ground-truth rows",
                                      results.rows(), ground_truth.rows()));
  }
  if (k > results.dims() || k > ground_truth.dims()) {
    throw InvalidArgument(
        std::format("recall_at_k: k = {} exceeds the result width {} or ground-truth width {}", k,
                    results.dims(), ground_truth.dims()));
  }

  std::vector<std::uint32_t> got;
  std::vector<std::uint32_t> want;
  std::vector<std::uint32_t> common;
  double total = 0.0;
  for (std::size_t q = 0; q < results.rows(); ++q) {
    const auto r = results.row(q).first(k);
    const auto g = ground_truth.row(q).first(k);
    got.assign(r.begin(), r.end());
    want.assign(g.begin(), g.end());
    std::ranges::sort(got);
    std::ranges::sort(want);
    got.erase(std::ranges::unique(got).begin(), got.end());
    want.erase(std::ranges::unique(want).begin(), want.end());
    common.clear();
    std::ranges::set_intersection(got, want, std::back_inserter(common));
    total += static_cast<double>(common.size()) / static_cast<double>(k);
  }
  return total / static_cast<double>(results.rows());
}

}  // namespace vindex
