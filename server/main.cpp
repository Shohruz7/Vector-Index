// vindex-server: the HTTP server (ADR 0016).
//
//   vindex-server                          serve; the settings are VINDEX_* variables
//   vindex-server restore <file> <name>    make a collection from a copy of a snapshot
#include <signal.h>  // NOLINT(modernize-deprecated-headers): sigwait and pthread_sigmask
#include <unistd.h>

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <format>
#include <iostream>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>

#include "api.hpp"
#include "collection.hpp"
#include "collections.hpp"
#include "http_server.hpp"
#include "metrics.hpp"
#include "persist/environment.hpp"
#include "persist/posix_file.hpp"
#include "service.hpp"
#include "settings.hpp"
#include "uploader.hpp"
#include "vindex/error.hpp"

namespace {

using vindex::InvalidArgument;
using namespace vindex::server;  // NOLINT(google-build-using-namespace): this is its program

void print(const std::string& line) {
  // Locked as a whole, so lines of two threads don't mix. libc++ has a data race in std::cerr.
  (void)std::fputs((line + "\n").c_str(), stderr);
}

int serve() {
  const Settings settings = read_settings(vindex::persist::environment());

  // A shell script starts background programs with SIGINT ignored, and an ignored signal never
  // reaches sigwait().
  (void)::signal(SIGTERM, SIG_DFL);
  (void)::signal(SIGINT, SIG_DFL);
  // Before any thread starts, so that all of them leave the signals to sigwait() below.
  sigset_t signals{};
  sigemptyset(&signals);
  sigaddset(&signals, SIGTERM);
  sigaddset(&signals, SIGINT);
  pthread_sigmask(SIG_BLOCK, &signals, nullptr);

  // These two come before the collections, which use them until they are closed.
  Metrics metrics;
  std::optional<Uploader> uploader;
  if (!settings.s3_url.empty()) {
    uploader.emplace(UploaderOptions{
        .url = settings.s3_url,
        .environment = without_settings(vindex::persist::environment()),
        .log = [](std::string_view line,
                  const std::string& collection) { print(event_line("info", line, collection)); },
        .warn =
            [](std::string_view line, const std::string& collection) {
              print(event_line("warning", line, collection));
            },
        .on_failure =
            [&metrics](const std::string& collection) { metrics.upload_failed(collection); }});
  }
  const auto options_of = [&](const std::string& collection) {
    CollectionOptions options = settings.collection;
    options.log = [name = std::string(collection)](std::string_view line) {
      print(event_line("info", line, name));
    };
    options.warn = [name = std::string(collection)](std::string_view line) {
      print(event_line("warning", line, name));
    };
    options.on_sync = [&metrics, name = std::string(collection)](auto duration) {
      metrics.synced(name, duration);
    };
    options.on_snapshot = [&metrics, &uploader, name = std::string(collection)](
                              const std::filesystem::path& snapshot, auto duration) {
      if (duration) {
        metrics.took_snapshot(name, *duration);
      }
      if (uploader) {
        uploader->add(name, snapshot);
      }
    };
    return options;
  };
  Collections collections(settings.data,
                          {.collection = options_of,
                           .log = [](std::string_view line) { print(event_line("warning", line)); },
                           .max_memory = settings.max_memory,
                           .searches = settings.searches});
  Service service(settings, collections, metrics,
                  [](std::string_view line) { print(event_line("error", line)); });
  HttpServer server(settings, service, [&metrics](const RequestRecord& request) {
    metrics.answered(request);
    print(request_line(request));
  });
  print(event_line("info", std::format("listening on {}:{}", settings.host, server.port())));

  std::atomic<bool> gave_up = false;
  std::jthread serving([&] {
    if (!server.serve()) {
      gave_up = true;
      ::kill(::getpid(), SIGTERM);  // wakes the main thread
    }
  });
  int signal = 0;
  sigwait(&signals, &signal);
  print(event_line("info", "stopping"));
  server.stop();
  serving.join();
  return gave_up ? 1 : 0;
  // `collections` syncs and closes everything as it goes.
}

int restore(const std::filesystem::path& snapshot, const std::string& name) {
  const std::map<std::string, std::string> environment = vindex::persist::environment();
  const auto data = environment.find("VINDEX_DATA");
  if (data == environment.end() || data->second.empty()) {
    throw InvalidArgument("VINDEX_DATA must be set to the data directory");
  }
  if (!valid_name(name)) {
    throw InvalidArgument(std::format("{} can't be a collection's name", name));
  }
  const std::filesystem::path directory = data->second;
  const vindex::persist::FileLock lock(directory / "LOCK");  // refuses while a server runs
  Collection::restore(snapshot, directory / name);
  print(event_line("info", std::format("restored from {}", snapshot.string()), name));
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const std::span args(argv, static_cast<std::size_t>(argc));
    if (args.size() == 1) {
      return serve();
    }
    if (args.size() == 4 && std::string_view(args[1]) == "restore") {
      return restore(args[2], args[3]);
    }
    std::cerr << "usage: vindex-server\n       vindex-server restore <snapshot file> <name>\n";
    return 2;
  } catch (const std::exception& e) {
    print(event_line("error", e.what()));
    return 1;
  }
}
