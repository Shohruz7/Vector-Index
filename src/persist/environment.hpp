#pragma once

#include <map>
#include <string>

namespace vindex::persist {

/// The environment variables of this process. Call it before other threads change them.
[[nodiscard]] std::map<std::string, std::string> environment();

}  // namespace vindex::persist
