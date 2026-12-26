#include "quant/scalar_quantizer.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <format>
#include <limits>

#include "distance/kernels.hpp"
#include "vindex/error.hpp"

namespace vindex::quant {

ScalarQuantizer ScalarQuantizer::train(Metric metric, const Matrix<float>& rows, std::size_t count,
                                       const std::function<bool(std::size_t)>& skip) {
  if (count == 0 || count > rows.rows()) {
    throw InvalidArgument(
        std::format("quantizer: need 1 to {} training rows, got {}", rows.rows(), count));
  }
  if (rows.dims() > distance::max_i8_dims) {
    throw InvalidArgument(std::format("quantizer: at most {} dims for int8, got {}",
                                      distance::max_i8_dims, rows.dims()));
  }
  float lo = std::numeric_limits<float>::max();
  float hi = std::numeric_limits<float>::lowest();
  for (std::size_t i = 0; i < count; ++i) {
    if (skip && skip(i)) {
      continue;
    }
    for (const float x : rows.row(i)) {
      lo = std::min(lo, x);
      hi = std::max(hi, x);
    }
  }
  if (lo > hi) {  // every row was skipped
    lo = hi = 0.0F;
  }
  // In double: hi - lo can exceed FLT_MAX.
  float scale = 0.0F;
  double offset = 0.0;
  if (metric == Metric::l2) {
    // The data's min..max onto [-127, 127]; the offset cancels in a - b.
    scale = static_cast<float>((static_cast<double>(hi) - static_cast<double>(lo)) / 254.0);
    offset = (static_cast<double>(hi) + static_cast<double>(lo)) / 2.0;
  } else {
    // No offset, so the integer dot product stays proportional to the real one.
    scale = static_cast<float>(static_cast<double>(std::max(std::abs(lo), std::abs(hi))) / 127.0);
  }
  if (scale == 0.0F) {
    scale = 1.0F;  // all values equal (or all zero)
  }
  return {metric, scale, offset};
}

void ScalarQuantizer::encode(std::span<const float> v, std::span<std::int8_t> out) const noexcept {
  assert(v.size() == out.size());
  const auto scale = static_cast<double>(scale_);
  for (std::size_t i = 0; i < v.size(); ++i) {
    assert(std::isfinite(v[i]));
    // Clamped before the cast: a query far outside the trained range would overflow it.
    const double code = std::clamp((static_cast<double>(v[i]) - offset_) / scale, -127.0, 127.0);
    out[i] = static_cast<std::int8_t>(std::lround(code));
  }
}

float ScalarQuantizer::to_metric(float code_distance) const noexcept {
  const float real = code_distance * scale_ * scale_;
  return metric_ == Metric::cosine ? 1.0F + real : real;
}

}  // namespace vindex::quant
