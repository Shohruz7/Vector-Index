// Settings from the environment, and the tokens (ADR 0016).
#include "settings.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <format>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "vindex/error.hpp"

namespace {

using vindex::InvalidArgument;
using vindex::server::Access;
using vindex::server::access_of;
using vindex::server::Durability;
using vindex::server::read_settings;
using vindex::server::Settings;

using Environment = std::map<std::string, std::string>;

constexpr const char* read_token = "read-0123456789abcdef";
constexpr const char* write_token = "write-0123456789abcdef";

Environment with(const Environment& changes = {}) {
  Environment e{{"VINDEX_DATA", "/data"},
                {"VINDEX_READ_TOKEN", read_token},
                {"VINDEX_WRITE_TOKEN", write_token},
                {"HOME", "/somewhere"}};
  for (const auto& [name, value] : changes) {
    e[name] = value;
  }
  return e;
}

std::string refusal(const Environment& e) {
  try {
    (void)read_settings(e);
  } catch (const InvalidArgument& error) {
    return error.what();
  }
  return "accepted";
}

TEST(Settings, Defaults) {
  const Settings s = read_settings(with());
  EXPECT_EQ(s.host, "127.0.0.1");  // never open to the network unless asked
  EXPECT_EQ(s.port, 8080);
  EXPECT_EQ(s.data, "/data");
  EXPECT_EQ(s.collection.mode, Durability::durable);
  EXPECT_GE(s.searches, 1U);
  EXPECT_TRUE(s.s3_url.empty());
}

TEST(Settings, ReadsEveryOne) {
  const Settings s = read_settings(with({{"VINDEX_LISTEN", "0.0.0.0:0"},
                                         {"VINDEX_MAX_MEMORY", "1000"},
                                         {"VINDEX_THREADS", "7"},
                                         {"VINDEX_SEARCHES", "3"},
                                         {"VINDEX_S3_URL", "s3://bucket/some/prefix/"},
                                         {"VINDEX_DURABILITY", "fast"},
                                         {"VINDEX_GROUP_WAIT_MS", "2"},
                                         {"VINDEX_SYNC_INTERVAL_MS", "50"},
                                         {"VINDEX_SNAPSHOT_POINTS", "10"},
                                         {"VINDEX_COMPACT_THREADS", "4"},
                                         {"VINDEX_KERNEL", "scalar"}}));  // the library's own
  EXPECT_EQ(s.host, "0.0.0.0");
  EXPECT_EQ(s.port, 0);
  EXPECT_EQ(s.max_memory, 1000U);
  EXPECT_EQ(s.threads, 7U);
  EXPECT_EQ(s.searches, 3U);
  EXPECT_EQ(s.s3_url, "s3://bucket/some/prefix");
  EXPECT_EQ(s.collection.mode, Durability::fast);
  EXPECT_EQ(s.collection.group_wait, std::chrono::milliseconds(2));
  EXPECT_EQ(s.collection.sync_interval, std::chrono::milliseconds(50));
  EXPECT_EQ(s.collection.snapshot_points, 10U);
  EXPECT_EQ(s.collection.compact_threads, 4U);
}

TEST(Settings, RefusesBadOnesByName) {
  const std::vector<std::pair<std::string, std::string>> bad{
      {"VINDEX_LISTEN", "8080"},
      {"VINDEX_LISTEN", ":8080"},
      {"VINDEX_LISTEN", "host:65536"},
      {"VINDEX_LISTEN", "host:"},
      {"VINDEX_MAX_MEMORY", "4GiB"},
      {"VINDEX_MAX_MEMORY", "-1"},
      {"VINDEX_THREADS", "0"},
      {"VINDEX_SEARCHES", ""},
      {"VINDEX_S3_URL", "https://b"},
      {"VINDEX_S3_URL", "s3://"},
      {"VINDEX_DURABILITY", "none"},
      {"VINDEX_GROUP_WAIT_MS", "1.5"},
      {"VINDEX_SYNC_INTERVAL_MS", "0"},
      {"VINDEX_SNAPSHOT_POINTS", "0"},
      {"VINDEX_COMPACT_THREADS", " 1"},
      {"VINDEX_DATA", ""},
      {"VINDEX_READ_TOKEN", ""},
      {"VINDEX_READ_TOKEN", "short"},
      {"VINDEX_WRITE_TOKEN", read_token},
      {"VINDEX_WRITE_TOKEN", "with a space 0123456789"},
      {"VINDEX_DURABILTY", "fast"}};
  for (const auto& [name, value] : bad) {
    EXPECT_NE(refusal(with({{name, value}})).find(name), std::string::npos)
        << name << "=" << value << ": " << refusal(with({{name, value}}));
  }
}

TEST(Settings, NeverQuotesAToken) {
  EXPECT_EQ(refusal(with({{"VINDEX_READ_TOKEN", "hunter2"}})).find("hunter2"), std::string::npos);
  EXPECT_EQ(refusal(with({{"VINDEX_WRITE_TOKEN", read_token}})).find(read_token),
            std::string::npos);
}

TEST(Tokens, GiveTheirAccessAndNothingElseDoes) {
  const Settings s = read_settings(with());
  const std::string read = std::format("Bearer {}", read_token);
  EXPECT_EQ(access_of(read, s), Access::read);
  EXPECT_EQ(access_of(std::format("Bearer {}", write_token), s), Access::write);
  for (const std::string& bad :
       {std::string(), std::string("Bearer"), std::string("Bearer "), std::string(read_token),
        std::format("bearer {}", read_token), std::format("Basic {}", read_token),
        std::format("Bearer  {}", read_token), std::format("{} ", read),
        std::format("{}{}", read, read_token), std::format("{}x", read),
        read.substr(0, read.size() - 1), std::format("Bearer x{}", read_token),
        std::format("Bearer {}", std::string_view(write_token).substr(0, 5))}) {
    EXPECT_EQ(access_of(bad, s), Access::none) << bad;
  }
}

}  // namespace
