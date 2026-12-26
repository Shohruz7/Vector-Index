// Kills a process that writes to a collection, again and again, and checks after each kill that
// every acknowledged write is there (ADR 0015).
//
// VINDEX_CRASH_RUNS sets the number of kills (nightly: 200). This can't show a missing sync: what a
// killed process wrote stays in the system's memory. collection_test.cpp checks the syncs.
#include <fcntl.h>
#include <gtest/gtest.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "collection.hpp"
#include "crash_workload.hpp"
#include "distance/distance.hpp"
#include "log.hpp"
#include "temp_dir.hpp"
#include "vindex/index.hpp"
#include "vindex/metric.hpp"
#include "wal_format.hpp"

// macOS has no declaration of it.
// NOLINTNEXTLINE(readability-redundant-declaration,cppcoreguidelines-avoid-non-const-global-variables)
extern char** environ;

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using std::chrono::microseconds;
using vindex::server::Collection;
using vindex::server::CollectionOptions;
using vindex::server::Remove;
using vindex::server::Request;
using vindex::server::Upsert;
using vindex::test::crash_ids;
using vindex::test::crash_params;
using vindex::test::crash_request;
using vindex::test::crash_writers;
using vindex::test::Log;
using vindex::test::TempDir;

using Points = std::map<std::uint64_t, std::vector<float>>;

/// What one writer sent and what it was told.
struct Writer {
  std::uint64_t next = 0;             // the next request
  std::optional<std::uint64_t> sent;  // has no answer yet
  Points points;                      // after every request before `next`
};

void apply_request(Points& points, const Request& request) {
  if (const auto* ids = std::get_if<Remove>(&request)) {
    for (const std::uint64_t id : *ids) {
      points.erase(id);
    }
    return;
  }
  for (const auto& p : std::get<Upsert>(request)) {
    points.insert_or_assign(p.id, p.vector);
  }
}

/// How the child was doing when it was killed.
struct Killed {
  std::string output;
  bool by_us = false;
};

/// Starts the writer, kills it after a random time, and returns all it reported.
Killed run_and_kill(const std::vector<std::string>& arguments, std::mt19937& rng,
                    bool while_opening) {
  std::array<int, 2> pipe{};
  if (::pipe(pipe.data()) != 0) {
    ADD_FAILURE() << "pipe";
    return {};
  }
  posix_spawn_file_actions_t actions{};
  ::posix_spawn_file_actions_init(&actions);
  ::posix_spawn_file_actions_adddup2(&actions, pipe[1], STDOUT_FILENO);
  ::posix_spawn_file_actions_addclose(&actions, pipe[0]);
  ::posix_spawn_file_actions_addclose(&actions, pipe[1]);
  std::vector<std::string> owned = arguments;
  std::vector<char*> argv;
  argv.reserve(owned.size() + 1);
  for (std::string& a : owned) {
    argv.push_back(a.data());
  }
  argv.push_back(nullptr);
  pid_t child = 0;
  const int error = ::posix_spawn(&child, argv[0], &actions, nullptr, argv.data(), environ);
  ::posix_spawn_file_actions_destroy(&actions);
  (void)::close(pipe[1]);
  if (error != 0) {
    ADD_FAILURE() << "can't start " << arguments[0];
    (void)::close(pipe[0]);
    return {};
  }

  // During the opening, or while it writes.
  const std::string_view signal = while_opening ? "O\n" : "R\n";
  const microseconds delay(rng() % (while_opening ? 5'000 : 60'000));
  Clock::time_point kill_at = Clock::now() + std::chrono::seconds(60);  // if it hangs
  bool seen = false;
  bool killed = false;
  Killed result;
  std::array<char, 4096> buffer{};
  while (true) {
    const auto left = std::chrono::duration_cast<microseconds>(kill_at - Clock::now());
    if (!killed && left.count() <= 0) {
      EXPECT_TRUE(seen) << "the writer hangs: " << result.output;
      (void)::kill(child, SIGKILL);
      killed = true;
    }
    pollfd readable{.fd = pipe[0], .events = POLLIN, .revents = 0};
    // Whole milliseconds are too coarse for the last one, so that one is spent looping.
    const int wait = killed ? -1 : static_cast<int>(std::max<long long>(left.count(), 0) / 1000);
    if (::poll(&readable, 1, wait) <= 0) {
      continue;
    }
    const ssize_t n = ::read(pipe[0], buffer.data(), buffer.size());
    if (n <= 0) {
      break;  // the child is gone, and everything it wrote is read
    }
    result.output.append(buffer.data(), static_cast<std::size_t>(n));
    if (!seen && (result.output.starts_with(signal) ||
                  result.output.find("\n" + std::string(signal)) != std::string::npos)) {
      seen = true;
      kill_at = Clock::now() + delay;
    }
  }
  (void)::close(pipe[0]);
  int status = 0;
  (void)::waitpid(child, &status, 0);
  result.by_us = WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL;
  return result;
}

class CrashTest {
 public:
  CrashTest(fs::path directory, std::uint64_t seed, bool early)
      : directory_(std::move(directory)),
        seed_(seed),
        early_(early),
        rng_(static_cast<unsigned>(seed)) {
    Log log;
    (void)Collection::create(directory_, crash_params, options(log));
  }

  /// Kills a writer once. "" if nothing acknowledged is lost and nothing else is wrong.
  std::string kill_once() {
    std::vector<std::string> arguments{VINDEX_CRASH_WRITER, directory_.string(),
                                       std::to_string(seed_), rng_() % 2 == 0 ? "durable" : "fast",
                                       early_ ? "early" : "honest"};
    for (const Writer& w : writers_) {
      arguments.push_back(std::to_string(w.next));
    }
    const Killed killed = run_and_kill(arguments, rng_, rng_() % 5 == 0);
    if (!killed.by_us) {
      return "the writer ended by itself: " + killed.output;
    }
    read_report(killed.output);
    if (rng_() % 3 == 0) {  // kill the recovery from that as well
      arguments[4] = "idle";
      const Killed again = run_and_kill(arguments, rng_, true);
      if (!again.by_us) {
        return "the recovery ended by itself: " + again.output;
      }
      count("recovery", again.output.find("R\n") == std::string::npos);
    }
    Log log;
    const Collection c = Collection::open(directory_, options(log));
    count("torn write", log.has("unfinished write"));
    return check(c);
  }

  /// What was going on at the kills.
  [[nodiscard]] const std::map<std::string, int>& kinds() const { return kinds_; }
  [[nodiscard]] std::uint64_t acknowledged() const { return acknowledged_; }

 private:
  static CollectionOptions options(Log& log) {
    CollectionOptions o;
    o.log = [&log](std::string_view line) { log.add(line); };
    return o;
  }

  void count(const std::string& kind, bool happened) { kinds_[kind] += happened ? 1 : 0; }

  void read_report(const std::string& output) {
    std::istringstream lines(output);
    bool snapshot = false;
    bool compaction = false;
    bool open = false;
    for (std::string line; std::getline(lines, line);) {
      std::istringstream words(line);
      char kind = 0;
      std::uint64_t w = 0;
      std::uint64_t n = 0;
      words >> kind >> w >> n;
      if (kind == 'S') {
        writers_.at(w).sent = n;
      } else if (kind == 'A') {
        Writer& writer = writers_.at(w);
        apply_request(writer.points, crash_request(seed_, w, n));
        writer.next = n + 1;
        writer.sent.reset();
        ++acknowledged_;
      } else if (kind == 'R') {
        open = true;
      } else if (line.find("snapshot ") != std::string::npos) {
        snapshot = line.ends_with(": started");
      } else if (line.find("compaction: ") != std::string::npos) {
        compaction = line.ends_with(": started");
      }
    }
    count("opening", !open);
    count("snapshot", snapshot);
    count("compaction", compaction);
  }

  std::string check(const Collection& c) {
    std::vector<float> query(crash_params.dims);
    for (float& x : query) {
      x = static_cast<float>(rng_() % 1000);
    }
    std::map<std::uint64_t, float> found;
    for (const auto& n : c.search(query, crash_params.capacity, crash_params.capacity)) {
      found.emplace(n.label, n.distance);
    }
    if (found.size() != c.stats().size) {
      return "an exhaustive search doesn't find every point";
    }
    Points all;
    for (std::uint64_t w = 0; w < crash_writers; ++w) {
      Writer& writer = writers_.at(w);
      const std::map<std::uint64_t, float> stored(found.lower_bound(w * crash_ids),
                                                  found.lower_bound((w + 1) * crash_ids));
      if (stored != distances(writer.points, query)) {
        // Then the request without an answer must be there, all of it.
        Points with_sent = writer.points;
        if (writer.sent) {
          apply_request(with_sent, crash_request(seed_, w, *writer.sent));
        }
        if (!writer.sent || stored != distances(with_sent, query)) {
          return "writer " + std::to_string(w) + ": the points are not those after request " +
                 std::to_string(writer.next) + ", with or without the one in progress";
        }
        writer.points = with_sent;
        writer.next = *writer.sent + 1;
        count("unanswered but stored", true);
      }
      writer.sent.reset();
      all.insert(writer.points.begin(), writer.points.end());
    }
    if (!found.empty() && found.rbegin()->first >= crash_writers * crash_ids) {
      return "an id that was never sent";
    }
    return recall_error(c, all);
  }

  static std::map<std::uint64_t, float> distances(const Points& points,
                                                  const std::vector<float>& query) {
    std::map<std::uint64_t, float> out;
    for (const auto& [id, v] : points) {
      out.emplace(id, vindex::distance::distance(vindex::Metric::l2, query, v));
    }
    return out;
  }

  /// Recall@10 at ef 40 over 20 queries must be at least 0.95.
  std::string recall_error(const Collection& c, const Points& all) {
    constexpr std::size_t k = 10;
    constexpr int queries = 20;
    if (all.size() < k) {
      return "";
    }
    std::size_t hits = 0;
    for (int q = 0; q < queries; ++q) {
      std::vector<float> query(crash_params.dims);
      for (float& x : query) {
        x = static_cast<float>(rng_() % 1000);
      }
      std::vector<float> exact;
      exact.reserve(all.size());
      for (const auto& [id, distance] : distances(all, query)) {
        exact.push_back(distance);
      }
      std::ranges::sort(exact);
      for (const auto& n : c.search(query, k, 40)) {
        hits += n.distance <= exact[k - 1] ? 1U : 0U;
      }
    }
    const double recall = static_cast<double>(hits) / (k * queries);
    return recall >= 0.95 ? "" : "recall@10 is " + std::to_string(recall);
  }

  fs::path directory_;
  std::uint64_t seed_;
  bool early_;
  std::mt19937 rng_;
  std::array<Writer, crash_writers> writers_;
  std::map<std::string, int> kinds_;
  std::uint64_t acknowledged_ = 0;
};

int runs() {
  const char* text = std::getenv("VINDEX_CRASH_RUNS");  // NOLINT(concurrency-mt-unsafe)
  return text == nullptr ? 10 : std::stoi(text);
}

TEST(CollectionCrash, NoAcknowledgedWriteIsLost) {
  constexpr int per_collection = 25;  // kills of one collection, each on top of the last
  std::map<std::string, int> kinds;
  std::uint64_t acknowledged = 0;
  for (int done = 0; done < runs(); done += per_collection) {
    const TempDir dir;
    const auto seed = static_cast<std::uint64_t>(done) + 1;
    CrashTest test(dir.file("c"), seed, false);
    for (int i = 0; i < std::min(per_collection, runs() - done); ++i) {
      ASSERT_EQ(test.kill_once(), "") << "seed " << seed << ", kill " << i;
    }
    for (const auto& [kind, n] : test.kinds()) {
      kinds[kind] += n;
    }
    acknowledged += test.acknowledged();
  }
  std::cout << "[crash] " << runs() << " kills, " << acknowledged << " acknowledged writes, 0 lost";
  for (const auto& [kind, n] : kinds) {
    std::cout << "; " << kind << ": " << n;
  }
  std::cout << '\n';
  EXPECT_GT(acknowledged, 0U);
  if (runs() >= 200) {  // or the kills miss what they are meant to hit
    for (const char* kind : {"opening", "recovery", "torn write", "snapshot", "compaction"}) {
      EXPECT_GT(kinds[kind], 0) << kind;
    }
  }
}

// The harness must be able to fail: this writer reports each write before it is even logged.
TEST(CollectionCrash, DetectsWritesAcknowledgedTooEarly) {
  const TempDir dir;
  CrashTest test(dir.file("c"), 1, true);
  std::string error;
  for (int i = 0; i < 50 && error.empty(); ++i) {
    error = test.kill_once();
  }
  EXPECT_NE(error.find("the points are not those after request"), std::string::npos) << error;
}

}  // namespace
