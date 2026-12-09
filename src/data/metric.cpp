#include "vindex/metric.hpp"

#include <format>

#include "vindex/error.hpp"

namespace vindex {

std::string_view to_string(Metric metric) noexcept {
  switch (metric) {
    case Metric::l2:
      return "l2";
    case Metric::inner_product:
      return "ip";
    case Metric::cosine:
      return "cosine";
  }
  return "unknown";
}

Metric parse_metric(std::string_view name) {
  if (name == "l2" || name == "euclidean") {
    return Metric::l2;
  }
  if (name == "ip" || name == "inner_product") {
    return Metric::inner_product;
  }
  if (name == "cosine" || name == "angular") {
    return Metric::cosine;
  }
  throw InvalidArgument(
      std::format("unknown metric '{}' (expected l2, ip, inner_product, cosine or angular)", name));
}

}  // namespace vindex
