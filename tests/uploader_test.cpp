// Uploading snapshots with a stand-in for the `aws` command, and running programs (ADR 0016).
#include "uploader.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>

#include "log.hpp"
#include "persist/process.hpp"
#include "temp_dir.hpp"

namespace {

namespace fs = std::filesystem;
using std::chrono::milliseconds;
using vindex::persist::ProcessResult;
using vindex::persist::run_process;
using vindex::server::Uploader;
using vindex::server::UploaderOptions;
using vindex::server::without_settings;
using vindex::test::Log;
using vindex::test::TempDir;
using Clock = std::chrono::steady_clock;

const std::map<std::string, std::string>& path_only() {
  static const std::map<std::string, std::string> variables{{"PATH", "/usr/bin:/bin"}};
  return variables;
}

std::string read(const fs::path& path) {
  std::ifstream in(path);
  return {std::istreambuf_iterator<char>(in), {}};
}

void write(const fs::path& path, std::string_view text) { std::ofstream(path) << text; }

bool eventually(const std::function<bool()>& condition) {
  for (int i = 0; i < 2000; ++i) {
    if (condition()) {
      return true;
    }
    std::this_thread::sleep_for(milliseconds(10));
  }
  return false;
}

TEST(RunProcess, ReturnsTheExitCodeAndTheEndOfTheOutput) {
  const ProcessResult r =
      run_process({"sh", "-c", "echo out; echo err >&2; exit 7"}, path_only(), {});
  EXPECT_EQ(r.exit_code, 7);
  EXPECT_EQ(r.output, "out\nerr\n");
  const ProcessResult much =
      run_process({"sh", "-c", "yes | head -c 100000; echo end"}, path_only(), {});
  EXPECT_EQ(much.exit_code, 0);
  EXPECT_EQ(much.output.size(), 2000U);
  EXPECT_TRUE(much.output.ends_with("end\n"));
}

TEST(RunProcess, PassesArgumentsAndVariablesAsTheyAre) {
  const ProcessResult r =
      run_process({"sh", "-c", "printf '%s|' \"$@\"; env", "x", "a b", "$HOME;"},
                  {{"PATH", "/usr/bin:/bin"}, {"ONE", "1 2"}}, {});
  EXPECT_TRUE(r.output.starts_with("a b|$HOME;|")) << r.output;
  EXPECT_NE(r.output.find("ONE=1 2\n"), std::string::npos) << r.output;
  EXPECT_EQ(r.output.find("HOME="), std::string::npos) << r.output;
}

TEST(RunProcess, ReportsAProgramThatIsMissingOrKilled) {
  EXPECT_EQ(run_process({"/no/such/program"}, path_only(), {}).exit_code, -1);
  EXPECT_EQ(run_process({"sh", "-c", "kill -KILL $$"}, path_only(), {}).exit_code, -1);
}

TEST(RunProcess, StopsAProgramEvenIfItIgnoresTheFirstSignal) {
  // On the heap: request_stop() is const in libstdc++ but not in libc++, so no plain variable
  // satisfies both the compiler and clang-tidy.
  const auto stop = std::make_unique<std::stop_source>();
  stop->request_stop();
  const auto start = Clock::now();
  EXPECT_EQ(run_process({"sleep", "60"}, path_only(), stop->get_token()).exit_code, -1);
  EXPECT_LT(Clock::now() - start, milliseconds(1900));
  (void)run_process({"sh", "-c", "trap '' TERM; while :; do sleep 0.1; done"}, path_only(),
                    stop->get_token());
  EXPECT_LT(Clock::now() - start, std::chrono::seconds(20));
}

class UploaderTest : public testing::Test {
 protected:
  UploaderTest() { fs::create_directory(s3()); }
  void start(milliseconds first_retry = milliseconds(20)) {
    uploader_ = std::make_unique<Uploader>(UploaderOptions{
        .url = "s3://bucket/some/prefix",
        .command = VINDEX_SOURCE_DIR "/tests/fake_aws_s3.sh",
        .environment = without_settings({{"PATH", "/usr/bin:/bin"},
                                         {"FAKE_S3", s3().string()},
                                         {"AWS_PROFILE", "p"},
                                         {"VINDEX_READ_TOKEN", "the-secret-token"}}),
        .first_retry = first_retry,
        .longest_retry = 4 * first_retry,
        .log =
            [this](std::string_view line, const std::string& collection) {
              log_.add(collection + ": " + std::string(line));
            },
        .warn =
            [this](std::string_view line, const std::string& collection) {
              log_.add(collection + ": " + std::string(line));
            },
        .on_failure = [this](const std::string&) { ++failures_; }});
  }
  void stop() { uploader_.reset(); }
  Uploader& uploader() { return *uploader_; }
  [[nodiscard]] fs::path s3() const { return dir_.file("s3"); }
  [[nodiscard]] fs::path copy(std::string_view name) const {
    return s3() / "bucket" / "some" / "prefix" / name;
  }
  fs::path snapshot(const char* name, std::string_view text) {
    write(dir_.file(name), text);
    return dir_.file(name);
  }
  [[nodiscard]] const Log& log() const { return log_; }
  [[nodiscard]] int failures() const { return failures_; }
  [[nodiscard]] auto calls() const {
    const std::string text = read(s3() / "calls");
    return std::ranges::count(text, '\n');
  }

 private:
  TempDir dir_;
  Log log_;
  std::atomic<int> failures_ = 0;
  std::unique_ptr<Uploader> uploader_;
};

TEST_F(UploaderTest, CopiesEachSnapshotUnderItsCollection) {
  start();
  uploader().add("docs", snapshot("snapshot-1.vidx", "one"));
  uploader().add("other", snapshot("snapshot-5.vidx", "five"));
  EXPECT_TRUE(eventually([&] { return log().has("other: snapshot-5.vidx uploaded"); }));
  EXPECT_TRUE(eventually([&] { return log().has("docs: snapshot-1.vidx uploaded"); }));
  EXPECT_EQ(read(copy("docs/snapshot-1.vidx")), "one");
  EXPECT_EQ(read(copy("other/snapshot-5.vidx")), "five");
  EXPECT_EQ(calls(), 2);
  const std::string environment = read(s3() / "env");
  EXPECT_NE(environment.find("AWS_PROFILE=p"), std::string::npos);
  EXPECT_EQ(environment.find("the-secret-token"), std::string::npos);
  EXPECT_EQ(environment.find("VINDEX_"), std::string::npos);
}

TEST_F(UploaderTest, TriesAgainUntilItWorks) {
  write(s3() / "fail", "");
  start();
  uploader().add("docs", snapshot("snapshot-1.vidx", "one"));
  EXPECT_TRUE(eventually([&] { return failures() >= 4; }));
  EXPECT_TRUE(log().has("no such bucket"));
  EXPECT_TRUE(log().has("next try in 20 ms"));
  EXPECT_TRUE(log().has("next try in 40 ms"));
  EXPECT_TRUE(eventually([&] { return log().has("next try in 80 ms"); }));
  EXPECT_FALSE(log().has("next try in 160 ms"));
  fs::remove(s3() / "fail");
  EXPECT_TRUE(eventually([&] { return log().has("uploaded"); }));
  EXPECT_EQ(read(copy("docs/snapshot-1.vidx")), "one");
}

TEST_F(UploaderTest, OnlyTheNewestSnapshotWaits) {
  write(s3() / "fail", "");
  start(milliseconds(1000));  // the next two are added before the second try, however busy it is
  uploader().add("docs", snapshot("snapshot-1.vidx", "one"));
  EXPECT_TRUE(eventually([&] { return failures() >= 1; }));
  uploader().add("docs", snapshot("snapshot-2.vidx", "two"));
  uploader().add("docs", snapshot("snapshot-3.vidx", "three"));
  fs::remove(s3() / "fail");
  EXPECT_TRUE(eventually([&] { return log().has("snapshot-3.vidx uploaded"); }));
  EXPECT_FALSE(fs::exists(copy("docs/snapshot-2.vidx")));
}

TEST_F(UploaderTest, GivesUpOnADeletedSnapshot) {
  start();
  uploader().add("docs", "/no/such/snapshot-1.vidx");
  EXPECT_TRUE(eventually([&] { return log().has("snapshot-1.vidx was deleted"); }));
  EXPECT_EQ(failures(), 0);
  uploader().add("docs", snapshot("snapshot-2.vidx", "two"));
  EXPECT_TRUE(eventually([&] { return log().has("snapshot-2.vidx uploaded"); }));
}

TEST_F(UploaderTest, StopsSoonEvenDuringAnUpload) {
  write(s3() / "hang", "");
  start();
  uploader().add("docs", snapshot("snapshot-1.vidx", "one"));
  EXPECT_TRUE(eventually([&] { return calls() == 1; }));
  const auto before = Clock::now();
  stop();
  EXPECT_LT(Clock::now() - before, std::chrono::seconds(10));
  EXPECT_TRUE(log().has("snapshot-1.vidx was not uploaded before the server stopped"));
}

}  // namespace
