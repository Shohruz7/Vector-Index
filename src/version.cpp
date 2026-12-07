// Scaffold only. M1 (docs/tasks/M1.md) adds loaders, brute force and recall.
#include "vindex/version.hpp"

namespace vindex {

std::string_view version() noexcept { return VINDEX_VERSION; }

}  // namespace vindex
