#include "persist/environment.hpp"

#include <unistd.h>

#include <string_view>

// macOS has no declaration of it.
// NOLINTNEXTLINE(readability-redundant-declaration,cppcoreguidelines-avoid-non-const-global-variables)
extern char** environ;

namespace vindex::persist {

std::map<std::string, std::string> environment() {
  std::map<std::string, std::string> out;
  // SAFETY: environ is null, or an array of C strings that ends with a null pointer (POSIX), and
  // the caller promises that nobody changes it meanwhile.
  for (const char* const* entry = environ; entry != nullptr && *entry != nullptr; ++entry) {
    const std::string_view text(*entry);
    if (const std::size_t equals = text.find('='); equals != std::string_view::npos) {
      out.emplace(text.substr(0, equals), text.substr(equals + 1));
    }
  }
  return out;
}

}  // namespace vindex::persist
