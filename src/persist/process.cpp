#include "persist/process.hpp"

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <format>
#include <utility>

namespace vindex::persist {

namespace {

using Clock = std::chrono::steady_clock;

/// The null-terminated array that POSIX wants. It points into `strings`.
std::vector<char*> pointers(std::vector<std::string>& strings) {
  std::vector<char*> out;
  out.reserve(strings.size() + 1);
  for (std::string& s : strings) {
    out.push_back(s.data());
  }
  out.push_back(nullptr);
  return out;
}

class Descriptor {
 public:
  explicit Descriptor(int fd) : fd_(fd) {}
  Descriptor(const Descriptor&) = delete;
  Descriptor& operator=(const Descriptor&) = delete;
  Descriptor(Descriptor&&) = delete;
  Descriptor& operator=(Descriptor&&) = delete;
  ~Descriptor() { close(); }
  void close() {
    if (fd_ >= 0) {
      (void)::close(std::exchange(fd_, -1));
    }
  }
  [[nodiscard]] int get() const { return fd_; }

 private:
  int fd_;
};

/// Starts it with its output going to `output`. 0 or an errno value.
int spawn(pid_t& child, std::vector<std::string>& arguments, std::vector<std::string>& variables,
          int output) {
  posix_spawn_file_actions_t actions{};
  posix_spawnattr_t attributes{};
  ::posix_spawn_file_actions_init(&actions);
  ::posix_spawnattr_init(&attributes);
  ::posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
  ::posix_spawn_file_actions_adddup2(&actions, output, STDOUT_FILENO);
  ::posix_spawn_file_actions_adddup2(&actions, output, STDERR_FILENO);
  // This process may block or ignore signals that have to reach the child.
  sigset_t none{};
  sigset_t reset{};
  sigemptyset(&none);
  sigemptyset(&reset);
  for (const int signal : {SIGTERM, SIGINT, SIGPIPE}) {
    sigaddset(&reset, signal);
  }
  ::posix_spawnattr_setsigmask(&attributes, &none);
  ::posix_spawnattr_setsigdefault(&attributes, &reset);
  ::posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
  // SAFETY: both arrays end with a null pointer and point into strings that outlive the call; the
  // child gets a copy.
  const int error = ::posix_spawnp(&child, arguments.front().c_str(), &actions, &attributes,
                                   pointers(arguments).data(), pointers(variables).data());
  ::posix_spawnattr_destroy(&attributes);
  ::posix_spawn_file_actions_destroy(&actions);
  return error;
}

enum class Read : std::uint8_t { some, nothing, end };

/// Appends what can be read within 50 ms.
Read read_some(int fd, std::string& output) {
  pollfd ready{.fd = fd, .events = POLLIN, .revents = 0};
  if (::poll(&ready, 1, 50) <= 0) {
    return Read::nothing;
  }
  std::array<char, 1024> buffer{};
  const ssize_t n = ::read(fd, buffer.data(), buffer.size());
  if (n <= 0) {
    return n < 0 && errno == EINTR ? Read::nothing : Read::end;
  }
  output.append(buffer.data(), static_cast<std::size_t>(n));
  constexpr std::size_t most = 2000;
  if (output.size() > most) {
    output.erase(0, output.size() - most);
  }
  return Read::some;
}

}  // namespace

ProcessResult run_process(std::vector<std::string> arguments,
                          const std::map<std::string, std::string>& environment,
                          const std::stop_token& stop) {
  std::vector<std::string> variables;
  variables.reserve(environment.size());
  for (const auto& [name, value] : environment) {
    variables.push_back(std::format("{}={}", name, value));
  }
  std::array<int, 2> ends{};
  if (::pipe(ends.data()) != 0) {
    return {.exit_code = -1, .output = "can't create a pipe"};
  }
  const Descriptor read_end(ends[0]);
  Descriptor write_end(ends[1]);
  // NOLINTBEGIN(cppcoreguidelines-pro-type-vararg,hicpp-vararg): POSIX fcntl
  (void)::fcntl(read_end.get(), F_SETFD, FD_CLOEXEC);
  (void)::fcntl(write_end.get(), F_SETFD, FD_CLOEXEC);
  // NOLINTEND(cppcoreguidelines-pro-type-vararg,hicpp-vararg)
  pid_t child = 0;
  if (spawn(child, arguments, variables, write_end.get()) != 0) {
    return {.exit_code = -1, .output = std::format("can't start {}", arguments.front())};
  }
  write_end.close();  // or the output would never end

  ProcessResult result;
  bool open = true;
  bool asked = false;
  Clock::time_point kill_at;
  int status = 0;
  while (true) {
    if (open) {
      open = read_some(read_end.get(), result.output) != Read::end;
    } else {
      (void)::poll(nullptr, 0, 10);
    }
    const pid_t ended = ::waitpid(child, &status, WNOHANG);
    if (ended == child) {
      break;
    }
    if (ended < 0 && errno != EINTR) {
      return result;  // somebody else waited for it
    }
    if (stop.stop_requested() && !asked) {
      (void)::kill(child, SIGTERM);
      asked = true;
      kill_at = Clock::now() + std::chrono::seconds(2);
    } else if (asked && Clock::now() > kill_at) {
      (void)::kill(child, SIGKILL);
    }
  }
  // What it wrote last. Its own children may still hold the pipe, so don't wait for the end.
  while (open && read_some(read_end.get(), result.output) == Read::some) {
  }
  if (WIFEXITED(status)) {
    result.exit_code = WEXITSTATUS(status);
  }
  return result;
}

}  // namespace vindex::persist
