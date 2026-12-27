// The vindex-server program (ADR 0016): start, stop, restore, and that no acknowledged write is
// lost when it is killed. VINDEX_CRASH_RUNS sets the number of kills (nightly: 200).
#include <fcntl.h>
#include <gtest/gtest.h>
#include <httplib.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <nlohmann/json.hpp>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "crash_workload.hpp"
#include "temp_dir.hpp"
#include "wal_format.hpp"

namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using vindex::server::Remove;
using vindex::server::Request;
using vindex::server::Upsert;
using vindex::test::crash_params;
using vindex::test::crash_request;
using vindex::test::crash_writers;
using vindex::test::TempDir;

constexpr const char* read_token = "read-0123456789abcdef";
constexpr const char* write_token = "write-0123456789abcdef";

bool has(std::string_view text, std::string_view part) {
  return text.find(part) != std::string_view::npos;
}

std::vector<char*> pointers(std::vector<std::string>& strings) {
  std::vector<char*> out;
  out.reserve(strings.size() + 1);
  for (std::string& s : strings) {
    out.push_back(s.data());
  }
  out.push_back(nullptr);
  return out;
}

/// A running vindex-server, killed if the test ends first.
class ServerProcess {
 public:
  ServerProcess(const fs::path& data, fs::path log, std::vector<std::string> arguments = {},
                std::vector<std::string> extra = {})
      : log_(std::move(log)) {
    arguments.insert(arguments.begin(), VINDEX_SERVER);
    std::vector<std::string> environment{
        "VINDEX_DATA=" + data.string(), std::string("VINDEX_READ_TOKEN=") + read_token,
        std::string("VINDEX_WRITE_TOKEN=") + write_token, "VINDEX_LISTEN=127.0.0.1:0"};
    environment.insert(environment.end(), extra.begin(), extra.end());
    for (const char* name : {"ASAN_OPTIONS", "UBSAN_OPTIONS", "TSAN_OPTIONS"}) {
      if (const char* value = std::getenv(name)) {  // NOLINT(concurrency-mt-unsafe)
        environment.push_back(std::format("{}={}", name, value));
      }
    }
    posix_spawn_file_actions_t actions{};
    ::posix_spawn_file_actions_init(&actions);
    ::posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, log_.c_str(),
                                       O_WRONLY | O_CREAT | O_TRUNC, 0600);
    // The server must stop on SIGINT even if it is started with that ignored, as shell scripts do.
    const auto before = std::signal(SIGINT, SIG_IGN);
    const int error = ::posix_spawn(&pid_, VINDEX_SERVER, &actions, nullptr,
                                    pointers(arguments).data(), pointers(environment).data());
    (void)std::signal(SIGINT, before);
    ::posix_spawn_file_actions_destroy(&actions);
    if (error != 0) {
      ADD_FAILURE() << "can't start " << VINDEX_SERVER;
      pid_ = 0;
    }
  }
  ServerProcess(const ServerProcess&) = delete;
  ServerProcess& operator=(const ServerProcess&) = delete;
  ServerProcess(ServerProcess&&) = delete;
  ServerProcess& operator=(ServerProcess&&) = delete;
  ~ServerProcess() { (void)stop(SIGKILL); }

  [[nodiscard]] std::string log() const {
    std::ifstream in(log_);
    return {std::istreambuf_iterator<char>(in), {}};
  }

  /// Waits until it listens. 0 if it doesn't.
  [[nodiscard]] int port() const {
    const std::string before = "listening on 127.0.0.1:";
    for (int i = 0; i < 3000; ++i) {
      const std::string text = log();
      const std::size_t at = text.find(before);
      if (at != std::string::npos && text.find('\n', at) != std::string::npos) {
        return std::stoi(text.substr(at + before.size()));
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ADD_FAILURE() << "the server doesn't listen: " << log();
    return 0;
  }

  void signal(int number) const { (void)::kill(pid_, number); }

  /// Its exit code, or minus the signal that ended it.
  int wait() {
    int status = 0;
    if (pid_ == 0 || ::waitpid(pid_, &status, 0) != pid_) {
      return -1000;
    }
    pid_ = 0;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
  }
  int stop(int number) {
    if (pid_ == 0) {
      return -1000;
    }
    signal(number);
    return wait();
  }

 private:
  fs::path log_;
  pid_t pid_ = 0;
};

httplib::Client client(int port) {
  httplib::Client c("127.0.0.1", port);
  c.set_default_headers({{"Authorization", std::string("Bearer ") + write_token}});
  c.set_read_timeout(60);
  return c;
}

class ServerProcessTest : public testing::Test {
 protected:
  ServerProcessTest() {
    // Writing to a server that was just killed would end this program without a word: the library
    // ignores the signal for servers, not for clients.
    (void)std::signal(SIGPIPE, SIG_IGN);
    fs::create_directory(data());
  }
  [[nodiscard]] fs::path data() const { return dir_.file("data"); }
  [[nodiscard]] fs::path file(const char* name) const { return dir_.file(name); }

 private:
  TempDir dir_;
};

TEST_F(ServerProcessTest, StopsCleanlyAndKeepsItsData) {
  for (const int number : {SIGTERM, SIGINT}) {
    ServerProcess server(data(), file("log"));
    auto c = client(server.port());
    ASSERT_TRUE(c.Put("/collections/docs", R"({"dims":2,"capacity":100})", ""));
    ASSERT_EQ(c.Post("/collections/docs/points",
                     std::format(R"({{"points":[{{"id":{},"vector":[1,2]}}]}})", number), "")
                  ->status,
              200);
    EXPECT_EQ(server.stop(number), 0) << server.log();
  }
  const ServerProcess server(data(), file("log"));
  auto c = client(server.port());
  EXPECT_EQ(json::parse(c.Get("/collections/docs/stats")->body)["size"], 2);
}

TEST_F(ServerProcessTest, FinishesARunningRequestBeforeItStops) {
  {
    ServerProcess server(data(), file("log"));
    auto c = client(server.port());
    ASSERT_TRUE(c.Put("/collections/docs", R"({"dims":2,"capacity":100})", ""));
    // Over 1 KB, so the client sends the body only once the server has asked for it.
    const std::string body = R"({"points":[{"id":1,"vector":[1,2]}]})" + std::string(2000, ' ');
    const auto r = c.Post(
        "/collections/docs/points", body.size(),
        [&](std::size_t offset, std::size_t length, httplib::DataSink& sink) {
          if (offset == 0) {
            server.signal(SIGTERM);
            for (int i = 0; i < 1000 && !has(server.log(), "stopping"); ++i) {
              std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
          }
          const std::string_view part = std::string_view(body).substr(offset, length);
          return sink.write(part.data(), part.size());
        },
        "application/json");
    ASSERT_TRUE(r) << httplib::to_string(r.error());
    EXPECT_EQ(r->status, 200) << r->body;
    EXPECT_TRUE(has(server.log(), "stopping"));
    EXPECT_EQ(server.wait(), 0) << server.log();
  }
  const ServerProcess server(data(), file("log"));
  auto c = client(server.port());
  EXPECT_EQ(json::parse(c.Get("/collections/docs/stats")->body)["size"], 1);
}

TEST_F(ServerProcessTest, RefusesToStartWithBadSettings) {
  ServerProcess unknown(data(), file("log"), {}, {"VINDEX_THREAD=3"});
  EXPECT_EQ(unknown.wait(), 1);
  EXPECT_TRUE(has(unknown.log(), "VINDEX_THREAD")) << unknown.log();
  EXPECT_FALSE(has(unknown.log(), write_token));

  const ServerProcess running(data(), file("log"));
  ASSERT_NE(running.port(), 0);
  ServerProcess same_data(data(), file("log2"));
  EXPECT_EQ(same_data.wait(), 1);
  EXPECT_TRUE(has(same_data.log(), "already in use")) << same_data.log();

  ServerProcess arguments(data(), file("log3"), {"serve"});
  EXPECT_EQ(arguments.wait(), 2);
}

TEST_F(ServerProcessTest, RestoresACollectionFromASnapshot) {
  const fs::path copy = file("snapshot-00000000000000000001.vidx");
  {
    ServerProcess server(data(), file("log"));
    auto c = client(server.port());
    ASSERT_TRUE(c.Put("/collections/docs", R"({"dims":2,"capacity":100})", ""));
    ASSERT_TRUE(c.Post("/collections/docs/points", R"({"points":[{"id":7,"vector":[1,2]}]})", ""));
    ASSERT_EQ(c.Post("/collections/docs/snapshot")->status, 200);
    fs::copy_file(data() / "docs" / copy.filename(), copy);

    ServerProcess while_running(data(), file("log2"), {"restore", copy.string(), "again"});
    EXPECT_EQ(while_running.wait(), 1);
    EXPECT_EQ(server.stop(SIGTERM), 0);
  }
  ServerProcess restore(data(), file("log"), {"restore", copy.string(), "again"});
  EXPECT_EQ(restore.wait(), 0) << restore.log();
  ServerProcess exists(data(), file("log"), {"restore", copy.string(), "docs"});
  EXPECT_EQ(exists.wait(), 1);
  ServerProcess bad_name(data(), file("log"), {"restore", copy.string(), "../x"});
  EXPECT_EQ(bad_name.wait(), 1);

  const ServerProcess server(data(), file("log"));
  auto c = client(server.port());
  EXPECT_EQ(json::parse(c.Post("/collections/again/search", R"({"vector":[1,2]})", "")->body),
            json::parse(R"({"results":[{"id":7,"distance":0.0}]})"));
}

TEST_F(ServerProcessTest, UploadsSnapshotsThatCanBeRestored) {
  fs::create_directories(file("bin"));
  fs::create_directory(file("s3"));
  fs::copy_file(VINDEX_SOURCE_DIR "/tests/fake_aws_s3.sh", file("bin") / "aws");
  {
    ServerProcess server(data(), file("log"), {},
                         {"VINDEX_S3_URL=s3://bucket/p", "FAKE_S3=" + file("s3").string(),
                          "PATH=" + file("bin").string() + ":/usr/bin:/bin"});
    auto c = client(server.port());
    ASSERT_TRUE(c.Put("/collections/docs", R"({"dims":2,"capacity":100})", ""));
    ASSERT_TRUE(c.Post("/collections/docs/points", R"({"points":[{"id":7,"vector":[1,2]}]})", ""));
    ASSERT_EQ(c.Post("/collections/docs/snapshot")->status, 200);
    for (int i = 0; i < 1000 && !has(server.log(), "00001.vidx uploaded"); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(has(server.log(), "00001.vidx uploaded")) << server.log();
    EXPECT_EQ(server.stop(SIGTERM), 0);
  }
  fs::remove_all(data());  // the disk is lost
  fs::create_directory(data());
  const fs::path copy = file("s3") / "bucket/p/docs/snapshot-00000000000000000001.vidx";
  ServerProcess restore(data(), file("log"), {"restore", copy.string(), "docs"});
  ASSERT_EQ(restore.wait(), 0) << restore.log();
  const ServerProcess server(data(), file("log"));
  EXPECT_EQ(json::parse(client(server.port()).Get("/collections/docs/stats")->body)["size"], 1);
}

TEST_F(ServerProcessTest, UploadsASnapshotThatWasThereAtTheStart) {
  fs::create_directories(file("bin"));
  fs::create_directory(file("s3"));
  fs::copy_file(VINDEX_SOURCE_DIR "/tests/fake_aws_s3.sh", file("bin") / "aws");
  {
    ServerProcess server(data(), file("log"));
    auto c = client(server.port());
    ASSERT_TRUE(c.Put("/collections/docs", R"({"dims":2,"capacity":100})", ""));
    ASSERT_TRUE(c.Put("/collections/empty", R"({"dims":2,"capacity":100})", ""));
    ASSERT_TRUE(c.Post("/collections/docs/points", R"({"points":[{"id":7,"vector":[1,2]}]})", ""));
    ASSERT_EQ(c.Post("/collections/docs/snapshot")->status, 200);
    EXPECT_EQ(server.stop(SIGTERM), 0);
  }
  const ServerProcess server(data(), file("log"), {},
                             {"VINDEX_S3_URL=s3://bucket/p", "FAKE_S3=" + file("s3").string(),
                              "PATH=" + file("bin").string() + ":/usr/bin:/bin"});
  for (int i = 0; i < 1000 && !has(server.log(), "00001.vidx uploaded"); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_TRUE(fs::exists(file("s3") / "bucket/p/docs/snapshot-00000000000000000001.vidx"));
  EXPECT_FALSE(fs::exists(file("s3") / "bucket/p/empty"));
}

TEST_F(ServerProcessTest, ADamagedCollectionDoesNotStopTheOthers) {
  {
    ServerProcess server(data(), file("log"));
    auto c = client(server.port());
    for (const char* name : {"good", "bad"}) {
      ASSERT_TRUE(c.Put(std::string("/collections/") + name, R"({"dims":2,"capacity":100})", ""));
    }
    EXPECT_EQ(server.stop(SIGTERM), 0);
  }
  fs::resize_file(data() / "bad/snapshot-00000000000000000000.vidx", 100);
  const ServerProcess server(data(), file("log"));
  auto c = client(server.port());
  const std::string search = R"({"vector":[1,2]})";
  EXPECT_EQ(c.Post("/collections/good/search", search, "")->status, 200);
  const auto r = c.Post("/collections/bad/search", search, "");
  EXPECT_EQ(r->status, 503);
  EXPECT_EQ(json::parse(r->body)["error"]["code"], "collection_unavailable");
  EXPECT_TRUE(has(c.Get("/metrics")->body, "vindex_collections_unavailable 1\n"));
  std::istringstream lines(server.log());
  std::string damaged;
  for (std::string line; std::getline(lines, line);) {
    damaged = has(line, "damaged snapshot") ? line : damaged;
  }
  EXPECT_TRUE(has(damaged, R"("level":"warning")")) << server.log();
}

// ---- kills ----

using Points = std::map<std::uint64_t, std::vector<float>>;

struct Writer {
  std::uint64_t next = 0;  // the first request without an answer
  Points points;           // after every request before `next`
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

httplib::Result send(httplib::Client& c, const Request& request) {
  if (const auto* ids = std::get_if<Remove>(&request)) {
    return c.Delete("/collections/crash/points", json{{"ids", *ids}}.dump(), "");
  }
  json points = json::array();
  for (const auto& p : std::get<Upsert>(request)) {
    points.push_back({{"id", p.id}, {"vector", p.vector}});
  }
  return c.Post("/collections/crash/points", json{{"points", points}}.dump(), "");
}

/// Writes until the server is gone.
void write_until_killed(int port, std::uint64_t seed, std::uint64_t w, Writer& writer) {
  auto c = client(port);
  while (true) {
    const Request request = crash_request(seed, w, writer.next);
    const auto r = send(c, request);
    if (!r) {
      return;
    }
    if (r->status == 503 && r->has_header("Retry-After")) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      continue;  // compacting: nothing was written
    }
    if (r->status != 200) {
      ADD_FAILURE() << r->status << r->body;
      return;
    }
    apply_request(writer.points, request);
    ++writer.next;
  }
}

/// Every point's id with its distances to two fixed vectors, which are whole numbers and exact.
using Seen = std::map<std::uint64_t, std::pair<float, float>>;

/// Empty if the server didn't answer.
Seen stored(httplib::Client& c) {
  Seen seen;
  for (const bool second : {false, true}) {
    const auto r =
        c.Post("/collections/crash/search",
               json{{"vector", second ? std::vector{1, 20, 300, 7} : std::vector{0, 0, 0, 0}},
                    {"k", 1000},
                    {"ef", 4096}}
                   .dump(),
               "");
    if (!r || r->status != 200) {
      ADD_FAILURE() << "the search failed";
      return {};
    }
    const json body = json::parse(r->body);  // must outlive the loop
    for (const json& hit : body["results"]) {
      auto& distances = seen[hit["id"].get<std::uint64_t>()];
      (second ? distances.second : distances.first) = hit["distance"].get<float>();
    }
  }
  return seen;
}

Seen expected(const Points& points) {
  Seen out;
  for (const auto& [id, v] : points) {
    const auto distance = [&](const std::vector<float>& q) {
      float sum = 0;
      for (std::size_t d = 0; d < v.size(); ++d) {
        sum += (v[d] - q[d]) * (v[d] - q[d]);
      }
      return sum;
    };
    out[id] = {distance({0, 0, 0, 0}), distance({1, 20, 300, 7})};
  }
  return out;
}

TEST_F(ServerProcessTest, AKillLosesNoAcknowledgedWrite) {
  const char* runs_text = std::getenv("VINDEX_CRASH_RUNS");  // NOLINT(concurrency-mt-unsafe)
  const int runs = runs_text == nullptr ? 5 : std::stoi(runs_text);
  constexpr std::uint64_t seed = 11;
  std::mt19937 rng(seed);  // NOLINT(cert-msc32-c,cert-msc51-cpp): fixed seed on purpose
  std::vector<Writer> writers(crash_writers);
  std::uint64_t unanswered_but_stored = 0;
  const std::vector<std::string> settings{"VINDEX_SNAPSHOT_POINTS=150"};

  for (int run = 0; run <= runs; ++run) {
    ServerProcess server(data(), file("log"), {}, settings);
    const int port = server.port();
    ASSERT_NE(port, 0) << "run " << run;
    auto c = client(port);
    if (run == 0) {
      const json params{{"dims", crash_params.dims},
                        {"m", crash_params.m},
                        {"ef_construction", crash_params.ef_construction},
                        {"capacity", crash_params.capacity}};
      ASSERT_EQ(c.Put("/collections/crash", params.dump(), "")->status, 201);
    }
    const Seen seen = stored(c);
    std::size_t points = 0;
    for (std::uint64_t w = 0; w < crash_writers; ++w) {
      Seen mine;
      for (const auto& [id, distances] : seen) {
        if (id / vindex::test::crash_ids == w) {
          mine.emplace(id, distances);
        }
      }
      points += mine.size();
      Writer& writer = writers[w];
      if (mine != expected(writer.points)) {
        // Otherwise the request that got no answer must be there as a whole.
        apply_request(writer.points, crash_request(seed, w, writer.next));
        ++writer.next;
        ++unanswered_but_stored;
        ASSERT_EQ(mine, expected(writer.points)) << "run " << run << ", writer " << w;
      }
    }
    ASSERT_EQ(points, seen.size());
    if (run == runs) {
      EXPECT_EQ(server.stop(SIGTERM), 0);
      break;
    }
    std::vector<std::thread> threads;
    threads.reserve(crash_writers);
    for (std::uint64_t w = 0; w < crash_writers; ++w) {
      threads.emplace_back(write_until_killed, port, seed, w, std::ref(writers[w]));
    }
    std::this_thread::sleep_for(std::chrono::microseconds(rng() % 150'000));
    EXPECT_EQ(server.stop(SIGKILL), -SIGKILL);
    for (std::thread& thread : threads) {
      thread.join();
    }
  }
  std::uint64_t acknowledged = 0;
  for (const Writer& writer : writers) {
    acknowledged += writer.next;
  }
  std::cout << std::format(
      "[crash] {} kills over HTTP, {} acknowledged writes, 0 lost; unanswered but stored: {}\n",
      runs, acknowledged - unanswered_but_stored, unanswered_but_stored);
  EXPECT_GT(acknowledged, 0U);
}

}  // namespace
