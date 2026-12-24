// Python bindings for vindex::Index (ADR 0013).
#include <nanobind/nanobind.h>

#include "vindex/index.hpp"

namespace nb = nanobind;

NB_MODULE(_vindex, m) {
  m.attr("__version__") = VINDEX_VERSION;
  m.attr("NO_LABEL") = vindex::no_label;
}
