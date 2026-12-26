#pragma once

// int8 scalar quantization with one scale for every dimension (ADR 0004), so plain integer
// distances between codes stay proportional to the real ones.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>

#include "vindex/matrix.hpp"
#include "vindex/metric.hpp"

namespace vindex::quant {

class ScalarQuantizer {
 public:
  /// Learns the scale from the first `count` rows (an index's Matrix has unused capacity rows),
  /// which must be finite (and already normalised for cosine). Throws InvalidArgument if
  /// count == 0, count > rows.rows() or rows.dims() > distance::max_i8_dims.
  /// Rows for which `skip` is true don't affect the scale; their codes may be clamped.
  [[nodiscard]] static ScalarQuantizer train(Metric metric, const Matrix<float>& rows,
                                             std::size_t count,
                                             const std::function<bool(std::size_t)>& skip = {});

  /// A quantizer train() returned earlier, from its scale() (finite, > 0) and offset() (finite).
  [[nodiscard]] static ScalarQuantizer from_parts(Metric metric, float scale,
                                                  double offset) noexcept {
    return {metric, scale, offset};
  }

  /// Writes v's codes, clamped to [-127, 127]. Precondition (asserted): v.size() == out.size(),
  /// v finite.
  void encode(std::span<const float> v, std::span<std::int8_t> out) const noexcept;

  /// The approximate real distance for a distance in code units (distance::distance on codes).
  [[nodiscard]] float to_metric(float code_distance) const noexcept;

  /// A code c stands for c * scale() + offset().
  [[nodiscard]] float scale() const noexcept { return scale_; }
  [[nodiscard]] double offset() const noexcept { return offset_; }

 private:
  ScalarQuantizer(Metric metric, float scale, double offset) noexcept
      : metric_(metric), scale_(scale), offset_(offset) {}

  Metric metric_;
  float scale_;
  // 0 except for L2. A double: the midpoint of large, close values has no float, and rounding it
  // would clamp one end of the range.
  double offset_;
};

}  // namespace vindex::quant
