#pragma once

#include <string_view>

namespace vindex {

/// Library version, recorded in every benchmark results file.
[[nodiscard]] std::string_view version() noexcept;

}  // namespace vindex
