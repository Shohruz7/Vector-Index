// Writes to a collection from several threads until it is killed (collection_crash_test.cpp):
//
//   vindex-crash-writer <directory> <seed> durable|fast honest|early|idle <first request per
//   writer>...
//
// Reports on standard output, one line per write() so that lines never mix:
//   O                    about to open the collection
//   R                    open
//   S <writer> <n>       about to send request n
//   A <writer> <n>       request n was acknowledged; with `early`, this is a lie
//   L <text>             a line of the collection's log
// With `idle` it only opens the collection.
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "collection.hpp"
#include "crash_workload.hpp"
#include "errors.hpp"
#include "persist/posix_file.hpp"
#include "wal_format.hpp"

namespace {

using vindex::persist::FileOps;
using vindex::persist::posix_ops;
using vindex::server::Collection;
using vindex::server::CollectionOptions;
using vindex::server::Durability;
using vindex::server::Remove;
using vindex::server::Request;
using vindex::server::Upsert;

void report(const std::string& line) {
  const std::string text = line + "\n";
  if (::write(STDOUT_FILENO, text.data(), text.size()) != static_cast<ssize_t>(text.size())) {
    std::_Exit(3);  // the test is gone
  }
}

/// In small pieces with pauses, so that a kill often lands inside a record.
FileOps piecewise() {
  FileOps ops = posix_ops;
  ops.write = [](int fd, const void* data, std::size_t size) {
    std::this_thread::sleep_for(std::chrono::microseconds(100));
    return posix_ops.write(fd, data, std::min<std::size_t>(size, 50));
  };
  return ops;
}

void send(Collection& collection, const Request& request) {
  while (true) {
    try {
      if (const auto* points = std::get_if<Upsert>(&request)) {
        collection.upsert(*points);
      } else {
        collection.remove(std::get<Remove>(request));
      }
      return;
    } catch (const vindex::server::Unavailable&) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
}

int run(std::span<char*> args) {
  const std::filesystem::path directory = args[1];
  const std::uint64_t seed = std::stoull(args[2]);
  const bool early = std::string_view(args[4]) == "early";
  CollectionOptions options;
  options.mode = std::string_view(args[3]) == "fast" ? Durability::fast : Durability::durable;
  options.sync_interval = std::chrono::milliseconds(20);
  options.snapshot_points = 150;
  options.compact_ratio = 0.3;
  options.log = [](std::string_view line) { report(std::format("L {}", line)); };
  static const FileOps ops = piecewise();

  report("O");
  Collection collection = Collection::open(directory, options, ops);
  report("R");
  while (std::string_view(args[4]) == "idle") {
    std::this_thread::sleep_for(std::chrono::seconds(1));
  }
  std::vector<std::thread> writers;
  writers.reserve(vindex::test::crash_writers);
  for (std::uint64_t w = 0; w < vindex::test::crash_writers; ++w) {
    writers.emplace_back([&, w, n = std::stoull(args[5 + w])]() mutable {
      try {
        for (;; ++n) {
          const Request request = vindex::test::crash_request(seed, w, n);
          report(std::format("S {} {}", w, n));
          if (early) {
            report(std::format("A {} {}", w, n));
          }
          send(collection, request);
          if (!early) {
            report(std::format("A {} {}", w, n));
          }
        }
      } catch (const std::exception& e) {
        report(std::format("L writer {} failed: {}", w, e.what()));
        std::_Exit(2);
      }
    });
  }
  for (auto& writer : writers) {
    writer.join();
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const std::span args(argv, static_cast<std::size_t>(argc));
    if (args.size() != 5 + vindex::test::crash_writers) {
      std::cerr << "started by the crash test only\n";
      return 2;
    }
    return run(args);
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
