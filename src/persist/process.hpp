#pragma once

#include <map>
#include <stop_token>
#include <string>
#include <vector>

namespace vindex::persist {

struct ProcessResult {
  int exit_code = -1;  // -1: it couldn't be started, or a signal ended it
  std::string output;  // the end of what it wrote, errors included; at most 2000 bytes
};

/// Runs a program and waits for it. `arguments[0]` is its path, or a name to look for in PATH; no
/// shell is involved. `environment` is all the variables it gets. It has no input. If `stop` is
/// requested, it gets a SIGTERM, and a SIGKILL if it is still there after 2 seconds.
[[nodiscard]] ProcessResult run_process(std::vector<std::string> arguments,
                                        const std::map<std::string, std::string>& environment,
                                        const std::stop_token& stop);

}  // namespace vindex::persist
