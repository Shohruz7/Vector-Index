// The HTTP API over a real socket (ADR 0016): endpoints, errors, limits, tokens, metrics and logs.
#include "http_server.hpp"

#include <gtest/gtest.h>
#include <httplib.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "api.hpp"
#include "collections.hpp"
#include "errors.hpp"
#include "log.hpp"
#include "metrics.hpp"
#include "service.hpp"
#include "settings.hpp"
#include "temp_dir.hpp"
#include "vindex/error.hpp"
#include "vindex/filter.hpp"
#include "vindex/index.hpp"
#include "wal.hpp"

namespace {

using nlohmann::json;
using vindex::server::ApiError;
using vindex::server::CollectionOptions;
using vindex::server::Collections;
using vindex::server::event_line;
using vindex::server::HttpServer;
using vindex::server::Metrics;
using vindex::server::request_line;
using vindex::server::RequestRecord;
using vindex::server::Service;
using vindex::server::Settings;
using vindex::test::Log;
using vindex::test::TempDir;

constexpr const char* read_token = "read-0123456789abcdef";
constexpr const char* write_token = "write-0123456789abcdef";

bool has(std::string_view text, std::string_view part) {
  return text.find(part) != std::string_view::npos;
}

httplib::Headers bearer(const char* token) {
  return {{"Authorization", std::format("Bearer {}", token)}};
}

class HttpServerTest : public testing::Test {
 public:
  HttpServerTest(const HttpServerTest&) = delete;
  HttpServerTest& operator=(const HttpServerTest&) = delete;
  HttpServerTest(HttpServerTest&&) = delete;
  HttpServerTest& operator=(HttpServerTest&&) = delete;
  ~HttpServerTest() override {
    release_compaction();
    server_.stop();
    serving_.join();
    EXPECT_TRUE(served_);
  }

 protected:
  HttpServerTest()
      : settings_(make_settings(dir_)),
        collections_(settings_.data, {.collection =
                                          [this](const std::string& name) {
                                            CollectionOptions o;
                                            o.log = [this](std::string_view line) {
                                              log_.add(line);
                                              if (line.ends_with("compaction: started")) {
                                                hold_compaction_.wait(true);
                                              }
                                            };
                                            o.on_sync = [this, name = std::string(name)](auto d) {
                                              metrics_.synced(name, d);
                                            };
                                            return o;
                                          },
                                      .log = [this](std::string_view line) { log_.add(line); },
                                      .max_memory = settings_.max_memory,
                                      .searches = settings_.searches}),
        service_(settings_, collections_, metrics_,
                 [this](std::string_view line) { log_.add(line); }),
        server_(settings_, service_,
                [this](const RequestRecord& r) {
                  metrics_.answered(r);
                  log_.add(request_line(r));
                }),
        serving_([this] { served_ = server_.serve(); }) {}

  [[nodiscard]] httplib::Client client(const char* token = write_token) const {
    httplib::Client c("127.0.0.1", server_.port());
    if (token != nullptr) {
      c.set_default_headers(bearer(token));
    }
    c.set_path_encode(false);  // tests send exact paths
    return c;
  }
  void create(const std::string& name = "docs", std::size_t dims = 2) {
    const auto r = client().Put("/collections/" + name,
                                std::format(R"({{"dims":{},"capacity":100}})", dims), "");
    ASSERT_TRUE(r);
    ASSERT_EQ(r->status, 201) << r->body;
  }
  /// The next compaction waits, after it has started, until release_compaction().
  void hold_compaction() { hold_compaction_ = true; }
  void release_compaction() {
    hold_compaction_ = false;
    hold_compaction_.notify_all();
  }
  void wait_for_log(std::string_view part) const {
    for (int i = 0; i < 1000 && !log_.has(part); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_TRUE(log_.has(part)) << part;
  }
  [[nodiscard]] const Settings& settings() const { return settings_; }
  [[nodiscard]] Service& service() { return service_; }
  [[nodiscard]] const Log& log() const { return log_; }

 private:
  static Settings make_settings(const TempDir& dir) {
    Settings s;
    s.data = dir.file("");
    s.port = 0;
    s.read_token = read_token;
    s.write_token = write_token;
    s.threads = 8;
    s.searches = 2;
    s.limits.body_bytes = 20'000;
    s.limits.search_body_bytes = 5'000;
    return s;
  }

  TempDir dir_;
  Log log_;
  std::atomic<bool> hold_compaction_ = false;
  Settings settings_;
  Metrics metrics_;
  Collections collections_;
  Service service_;
  HttpServer server_;
  bool served_ = false;
  std::thread serving_;
};

/// "<status> <code>", and checks the form of an error.
std::string outcome(const httplib::Result& r) {
  if (!r) {
    return "no answer: " + httplib::to_string(r.error());
  }
  if (r->status < 400) {
    return std::to_string(r->status);
  }
  const json body = json::parse(r->body, nullptr, false);
  if (body.is_discarded() || !body.contains("error") ||
      body["request_id"] != r->get_header_value("X-Request-Id") ||
      r->get_header_value("X-Request-Id").empty()) {
    return "malformed error: " + r->body;
  }
  EXPECT_FALSE(body["error"]["message"].get<std::string>().empty());
  return std::to_string(r->status) + " " + body["error"]["code"].get<std::string>();
}

constexpr const char* two_points =
    R"({"points":[{"id":1,"vector":[1,2],"tags":{"lang":"en"}},{"id":2,"vector":[3,4]}]})";

TEST_F(HttpServerTest, EveryEndpointWorks) {
  auto c = client();
  EXPECT_EQ(json::parse(client(nullptr).Get("/health")->body), json({{"status", "ok"}}));
  create();
  EXPECT_EQ(outcome(c.Put("/collections/docs", R"({"dims":2,"capacity":100})", "")), "200");
  EXPECT_EQ(json::parse(c.Post("/collections/docs/points", two_points, "")->body),
            json({{"upserted", 2}}));

  auto reader = client(read_token);
  EXPECT_EQ(json::parse(reader.Post("/collections/docs/search", R"({"vector":[1,2]})", "")->body),
            json::parse(R"({"results":[{"id":1,"distance":0.0},{"id":2,"distance":8.0}]})"));
  EXPECT_EQ(json::parse(reader
                            .Post("/collections/docs/search",
                                  R"({"vector":[9,9],"k":5,"filter":{"lang":"en"}})", "")
                            ->body)["results"]
                .size(),
            1U);
  EXPECT_EQ(json::parse(c.Post("/collections/docs/snapshot")->body), json({{"lsn", 1}}));
  EXPECT_EQ(json::parse(c.Delete("/collections/docs/points", R"({"ids":[2,77]})", "")->body),
            json({{"processed", 2}}));

  const json stats = json::parse(reader.Get("/collections/docs/stats")->body);
  EXPECT_EQ(stats["size"], 1);
  EXPECT_EQ(stats["last_lsn"], 2);
  EXPECT_EQ(stats["snapshot_lsn"], 1);
  EXPECT_EQ(stats["stopped"], "");
  EXPECT_EQ(stats["params"]["metric"], "l2");
  EXPECT_EQ(stats["params"]["capacity"], 100);
  EXPECT_GT(stats["memory_bytes"]["links"], 0);
}

TEST_F(HttpServerTest, FilteredSearchesMatchTheLibrary) {
  create();
  vindex::Index index({.dims = 2, .capacity = 100});
  json points = json::array();
  for (std::uint64_t id = 0; id < 90; ++id) {
    const std::vector<float> v{static_cast<float>(id * 37 % 101), static_cast<float>(id * 53 % 97)};
    const std::string color = id % 7 == 0 ? "red" : "blue";
    const std::string size = id % 2 == 0 ? "small" : "large";
    index.add(
        v, id,
        std::vector<vindex::Tag>{{.key = "color", .value = color}, {.key = "size", .value = size}});
    points.push_back({{"id", id}, {"vector", v}, {"tags", {{"color", color}, {"size", size}}}});
  }
  auto c = client();
  ASSERT_EQ(outcome(c.Post("/collections/docs/points", json{{"points", points}}.dump(), "")),
            "200");
  const std::vector<std::pair<json, vindex::Filter>> filters{
      {{{"color", "red"}}, {{"color", {"red"}}}},
      {{{"color", {"red", "blue"}}, {"size", "large"}},
       {{"color", {"red", "blue"}}, {"size", {"large"}}}},
      {{{"color", "green"}}, {{"color", {"green"}}}}};
  for (const auto& [sent, filter] : filters) {
    for (const float x : {0.0F, 50.0F, 90.0F}) {
      const std::vector<float> query{x, 40};
      const auto r =
          c.Post("/collections/docs/search",
                 json{{"vector", query}, {"k", 10}, {"ef", 20}, {"filter", sent}}.dump(), "");
      ASSERT_EQ(outcome(r), "200") << r->body;
      std::vector<std::uint64_t> found;
      const json body = json::parse(r->body);  // must outlive the loop
      for (const json& hit : body["results"]) {
        found.push_back(hit["id"]);
      }
      std::vector<std::uint64_t> expected;
      for (const auto& n : index.search_filtered(query, 10, 20, filter)) {
        expected.push_back(n.label);
      }
      EXPECT_EQ(found, expected) << sent;
      EXPECT_EQ(found.empty(), sent["color"] == "green");
    }
  }
}

// curl sends this type unless told otherwise, and the library limits such bodies to 8 KB.
TEST_F(HttpServerTest, TheContentTypeOfABodyDoesNotMatter) {
  create();
  json points = json::array();
  for (int i = 0; i < 400; ++i) {
    points.push_back({{"id", i}, {"vector", {i, 1}}});
  }
  const std::string body = json{{"points", points}}.dump();
  ASSERT_GT(body.size(), 8192U);
  // More points than the capacity: refused, but read and understood.
  EXPECT_EQ(
      outcome(client().Post("/collections/docs/points", body, "application/x-www-form-urlencoded")),
      "507 collection_full");
}

TEST_F(HttpServerTest, ErrorsHaveTheirStatusAndCode) {
  create();
  auto c = client();
  const auto search = [&](const std::string& body) {
    return outcome(c.Post("/collections/docs/search", body, "application/json"));
  };
  EXPECT_EQ(search("{"), "400 invalid_request");
  EXPECT_EQ(search(""), "400 invalid_request");
  EXPECT_EQ(search(R"({"vector":[1]})"), "400 invalid_request");
  EXPECT_EQ(search(R"({"vector":[1,2],"efs":3})"), "400 invalid_request");
  EXPECT_EQ(search(R"({"vector":[1,2],"k":1001})"), "400 invalid_request");
  EXPECT_EQ(search(std::string(5'001, ' ')), "413 too_large");
  EXPECT_EQ(outcome(c.Post("/collections/docs/points", std::string(20'001, ' '), "")),
            "413 too_large");
  EXPECT_EQ(outcome(c.Put("/collections/docs", R"({"dims":3,"capacity":100})", "")), "409 exists");
  EXPECT_EQ(outcome(c.Post("/collections/none/search", R"({"vector":[1,2]})", "")),
            "404 not_found");
  EXPECT_EQ(outcome(c.Get("/")), "404 not_found");
  EXPECT_EQ(outcome(c.Get("/collections/docs/search")), "404 not_found");
  EXPECT_EQ(outcome(c.Get("/collections/docs/stats/")), "400 invalid_request");
  EXPECT_EQ(outcome(c.Get("/collections/docs%2fstats")), "400 invalid_request");
  EXPECT_EQ(outcome(c.Get("/collections/../docs/stats")), "400 invalid_request");
  EXPECT_EQ(outcome(c.Get("/collections/Docs/stats")), "400 invalid_request");
  EXPECT_EQ(outcome(c.Put("/collections/-x", R"({"dims":3,"capacity":100})", "")),
            "400 invalid_request");
  EXPECT_EQ(
      outcome(c.Post("/collections/docs/points", httplib::UploadFormDataItems{{"a", "b", "", ""}})),
      "400 invalid_request");
  httplib::Headers zipped = bearer(write_token);
  zipped.emplace("Content-Encoding", "gzip");
  EXPECT_EQ(outcome(c.Post("/collections/docs/points", zipped, two_points, "")),
            "400 invalid_request");
  const auto chunked = [](std::size_t, httplib::DataSink& sink) {
    sink.write("{}", 2);
    sink.done();
    return true;
  };
  EXPECT_EQ(outcome(client().Post("/collections/docs/search", chunked, "")), "411 length_required");
  // Still in order after all that.
  EXPECT_EQ(search(R"({"vector":[1,2]})"), "200");
}

TEST_F(HttpServerTest, DuringACompactionOnlyWritesAreRefused) {
  create();
  auto c = client();
  ASSERT_EQ(outcome(c.Post("/collections/docs/points", two_points, "")), "200");
  hold_compaction();
  ASSERT_EQ(outcome(c.Delete("/collections/docs/points", R"({"ids":[1]})", "")), "200");
  wait_for_log("compaction: started");

  const auto refused = c.Post("/collections/docs/points", two_points, "");
  EXPECT_EQ(outcome(refused), "503 compacting");
  EXPECT_EQ(refused->get_header_value("Retry-After"), "1");
  EXPECT_EQ(outcome(c.Post("/collections/docs/search", R"({"vector":[1,2]})", "")), "200");
  EXPECT_EQ(json::parse(c.Get("/collections/docs/stats")->body)["compacting"], true);
  EXPECT_EQ(outcome(c.Get("/metrics")), "200");

  release_compaction();
  wait_for_log("compaction: done");
}

TEST_F(HttpServerTest, StorageErrorsSayWhetherWritesGoOn) {
  create();
  auto c = client();
  ASSERT_EQ(outcome(c.Post("/collections/docs/points", two_points, "")), "200");
  const std::filesystem::path docs = settings().data / "docs";
  // Something is in the way of the snapshot's file: that request fails, and nothing else.
  std::filesystem::create_directories(docs / vindex::server::snapshot_name(1) / "x");
  EXPECT_EQ(outcome(c.Post("/collections/docs/snapshot")), "507 storage_failed");
  EXPECT_EQ(outcome(c.Post("/collections/docs/points", two_points, "")), "200");
  // In the way of the next part of the log: the collection can't tell what is on the disk.
  std::filesystem::create_directory(docs / vindex::server::segment_name(3));
  EXPECT_EQ(outcome(c.Post("/collections/docs/snapshot")), "503 writes_stopped");
  const auto refused = c.Post("/collections/docs/points", two_points, "");
  EXPECT_EQ(outcome(refused), "503 writes_stopped");
  EXPECT_FALSE(refused->has_header("Retry-After"));
  EXPECT_EQ(outcome(c.Post("/collections/docs/search", R"({"vector":[1,2]})", "")), "200");
  EXPECT_FALSE(
      json::parse(c.Get("/collections/docs/stats")->body)["stopped"].get<std::string>().empty());
  EXPECT_TRUE(has(c.Get("/metrics")->body, "vindex_writes_stopped{collection=\"docs\"} 1\n"));
}

TEST_F(HttpServerTest, AStopBeforeServingIsNoFailure) {
  Settings other = settings();
  other.port = 0;
  HttpServer server(other, service(), [](const RequestRecord&) {});
  server.stop();
  EXPECT_TRUE(server.serve());
}

TEST_F(HttpServerTest, TokensAreCheckedFirst) {
  create();
  struct Case {
    const char* method;
    const char* path;
    bool write;
  };
  for (const Case& x :
       {Case{.method = "PUT", .path = "/collections/new", .write = true},
        Case{.method = "POST", .path = "/collections/docs/points", .write = true},
        Case{.method = "DELETE", .path = "/collections/docs/points", .write = true},
        Case{.method = "POST", .path = "/collections/docs/snapshot", .write = true},
        Case{.method = "POST", .path = "/collections/docs/search", .write = false},
        Case{.method = "GET", .path = "/collections/docs/stats", .write = false},
        Case{.method = "GET", .path = "/metrics", .write = false},
        Case{.method = "GET", .path = "/nothing", .write = false},
        Case{.method = "POST", .path = "/collections/no%2f/points", .write = false}}) {
    httplib::Request request;
    request.method = x.method;
    request.path = x.path;
    // Too large as well: the token decides.
    request.body = request.method == "GET" ? "" : std::string(30'000, ' ');
    EXPECT_EQ(outcome(client(nullptr).send(request)), "401 unauthorized") << x.path;
    EXPECT_EQ(outcome(client("wrong-0123456789abcdef").send(request)), "401 unauthorized")
        << x.path;
    if (x.write) {
      EXPECT_EQ(outcome(client(read_token).send(request)), "403 forbidden") << x.path;
    }
  }
}

TEST_F(HttpServerTest, HalfABodyIsNeverApplied) {
  create();
  const std::string body = two_points;
  // Promises more than it sends, so what arrives is a complete request but for the length.
  const auto r = client().Post(
      "/collections/docs/points", body.size() + 10,
      [&](std::size_t offset, std::size_t, httplib::DataSink& sink) {
        if (offset > 0) {
          return false;  // the client goes away
        }
        return sink.write(body.data(), body.size());
      },
      "application/json");
  EXPECT_FALSE(r);
  EXPECT_EQ(json::parse(client().Get("/collections/docs/stats")->body)["last_lsn"], 0);
}

TEST_F(HttpServerTest, ManyClientsAtOnce) {
  create();
  ASSERT_EQ(outcome(client().Post("/collections/docs/points", two_points, "")), "200");
  std::atomic<int> good = 0;
  {
    std::vector<std::jthread> threads;
    threads.reserve(12);  // more than the server has threads
    for (int t = 0; t < 12; ++t) {
      threads.emplace_back([&, t] {
        auto c = client();
        for (int i = 0; i < 25; ++i) {
          const std::string body =
              t % 4 == 0 ? std::format(R"({{"points":[{{"id":{},"vector":[{},1]}}]}})", 10 + t, i)
                         : R"({"vector":[1,2],"k":1})";
          const auto r = c.Post(
              t % 4 == 0 ? "/collections/docs/points" : "/collections/docs/search", body, "");
          good += r && (r->status == 200 || r->status == 503) ? 1 : 0;  // 503: compacting
        }
      });
    }
  }
  EXPECT_EQ(good, 12 * 25);
  EXPECT_EQ(json::parse(client().Get("/collections/docs/stats")->body)["size"], 5);
}

TEST_F(HttpServerTest, MetricsCountWhatHappened) {
  create();
  auto c = client();
  (void)c.Post("/collections/docs/points", two_points, "");
  (void)c.Post("/collections/docs/search", R"({"vector":[1,2]})", "");
  (void)c.Post("/collections/docs/search", "{", "");
  (void)c.Get("/collections/secret-path/%00");
  const auto r = client(read_token).Get("/metrics");
  ASSERT_EQ(outcome(r), "200");
  EXPECT_TRUE(r->get_header_value("Content-Type").starts_with("text/plain; version=0.0.4"));
  for (const std::string_view line :
       {"vindex_http_requests_total{route=\"search\",status=\"200\"} 1\n",
        "vindex_http_requests_total{route=\"search\",status=\"400\"} 1\n",
        "vindex_http_requests_total{route=\"unknown\",status=\"400\"} 1\n",
        "vindex_search_seconds_count{collection=\"docs\"} 1\n",
        "vindex_search_visited_nodes_sum{collection=\"docs\"} 2\n",
        "vindex_upsert_total{collection=\"docs\"} 2\n", "vindex_points{collection=\"docs\"} 2\n",
        "vindex_tombstone_ratio{collection=\"docs\"} 0\n",
        "vindex_writes_stopped{collection=\"docs\"} 0\n", "vindex_collections_unavailable 0\n"}) {
    EXPECT_TRUE(has(r->body, line)) << line << r->body;
  }
  EXPECT_FALSE(has(r->body, "vindex_wal_fsync_seconds_count{collection=\"docs\"} 0"));
  EXPECT_FALSE(has(r->body, "secret-path"));

  // Every sample belongs to a metric that was described once, and no sample repeats.
  std::set<std::string> described;
  std::set<std::string> samples;
  std::istringstream lines(r->body);
  for (std::string line; std::getline(lines, line);) {
    if (line.starts_with("# TYPE ")) {
      const std::string rest = line.substr(7);
      EXPECT_TRUE(described.insert(rest.substr(0, rest.find(' '))).second) << line;
    } else if (!line.starts_with('#')) {
      EXPECT_TRUE(samples.insert(line.substr(0, line.rfind(' '))).second) << line;
      std::string name = line.substr(0, line.find_first_of("{ "));
      for (const std::string_view suffix : {"_bucket", "_sum", "_count"}) {
        if (name.ends_with(suffix)) {
          name.resize(name.size() - suffix.size());
        }
      }
      EXPECT_TRUE(described.contains(name)) << line;
    }
  }
}

TEST_F(HttpServerTest, TokensAndBodiesAreNotLogged) {
  create();
  (void)client().Post("/collections/docs/points", R"({"points":"body-text"})", "");
  (void)client("wrong-token-0123456789").Get("/collections/docs/stats?wrong=query-text");
  // The server logs after it has answered.
  for (int i = 0; i < 200 && !log().has("401"); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_TRUE(log().has(R"("route":"upsert","status":400)"));
  EXPECT_TRUE(log().has(R"("status":401)"));
  for (const char* secret : {read_token, write_token, "wrong-token", "body-text", "query-text"}) {
    EXPECT_FALSE(log().has(secret)) << secret;
  }
}

TEST_F(HttpServerTest, UnexpectedErrorsGoToTheLogOnly) {
  const ApiError error =
      service().failed(std::make_exception_ptr(std::logic_error("the detail")), "id-7");
  EXPECT_EQ(error.status, 500);
  EXPECT_FALSE(has(error.message, "the detail"));
  EXPECT_TRUE(log().has("id-7"));
  EXPECT_TRUE(log().has("the detail"));
}

TEST_F(HttpServerTest, ASecondServerCannotTakeThePort) {
  Settings same = settings();
  same.port = static_cast<std::uint16_t>(client().port());
  EXPECT_THROW(HttpServer(same, service(), [](const RequestRecord&) {}), vindex::IoError);
}

TEST(EventLine, IsOneJsonObjectWhateverTheTextHas) {
  const std::string line = event_line("info", "a\n\"b\" \xff", "docs");
  EXPECT_FALSE(has(line, "\n"));
  const json object = json::parse(line);
  EXPECT_EQ(object["level"], "info");
  EXPECT_EQ(object["collection"], "docs");
  EXPECT_TRUE(object["message"].get<std::string>().starts_with("a\n\"b\" "));
  const std::string time = object["time"];
  EXPECT_EQ(time.size(), std::string_view("2026-12-26T00:00:00.000Z").size()) << time;
  EXPECT_FALSE(json::parse(event_line("info", "x")).contains("collection"));
}

}  // namespace
