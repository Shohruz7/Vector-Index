// Python bindings for vindex::Index (ADR 0013).
#include <nanobind/nanobind.h>

#include "vindex/index.hpp"

// NB_MODULE's signature takes the module by value.
// NOLINTNEXTLINE(performance-unnecessary-value-param)
NB_MODULE(_vindex, m) {
  m.attr("__version__") = VINDEX_VERSION;
  m.attr("NO_LABEL") = vindex::no_label;
}
