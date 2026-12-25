// Atomic file replacement (ADR 0007), with every system call failing once.
#include "persist/posix_file.hpp"

#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>

#include "temp_dir.hpp"
#include "vindex/error.hpp"

namespace {

namespace fs = std::filesystem;
using vindex::IoError;
using vindex::persist::AtomicFile;
using vindex::persist::FileOps;
using vindex::persist::map_file;
using vindex::persist::Mapping;
using vindex::persist::posix_ops;
using vindex::test::TempDir;

std::span<const std::byte> bytes_of(std::string_view text) {
  return std::as_bytes(std::span(text));
}

std::string content(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void replace(const fs::path& path, std::string_view text, const FileOps& ops = posix_ops) {
  AtomicFile file(path, ops);
  file.write(bytes_of("????"));
  file.write(bytes_of(text));
  file.write_start(bytes_of("head"));
  file.commit();
}

TEST(AtomicFile, CreatesAndReplaces) {
  const TempDir dir;
  const fs::path path = dir.file("a");
  replace(path, " one");
  EXPECT_EQ(content(path), "head one");
  replace(path, " 2");
  EXPECT_EQ(content(path), "head 2");
  EXPECT_FALSE(fs::exists(dir.file("a.tmp")));
}

TEST(AtomicFile, OverwritesALeftoverTmp) {
  const TempDir dir;
  std::ofstream(dir.file("a.tmp")) << "a much longer file left behind by a crash";
  replace(dir.file("a"), " new");
  EXPECT_EQ(content(dir.file("a")), "head new");
}

TEST(AtomicFile, WithoutCommitNothingChanges) {
  const TempDir dir;
  replace(dir.file("a"), " old");
  {
    AtomicFile(dir.file("a")).write(bytes_of("half"));
  }
  EXPECT_EQ(content(dir.file("a")), "head old");
  EXPECT_FALSE(fs::exists(dir.file("a.tmp")));
}

TEST(AtomicFile, AFailureUpToTheRenameKeepsTheOldFile) {
  FileOps no_write = posix_ops;
  no_write.write = [](int, const void*, std::size_t) -> ssize_t {
    errno = ENOSPC;
    return -1;
  };
  FileOps no_sync = posix_ops;
  no_sync.sync = [](int) {
    errno = EIO;
    return -1;
  };
  FileOps no_rename = posix_ops;
  no_rename.rename = [](const char*, const char*) {
    errno = EACCES;
    return -1;
  };
  for (const FileOps& ops : {no_write, no_sync, no_rename}) {
    const TempDir dir;
    replace(dir.file("a"), " old");
    try {
      replace(dir.file("a"), " new", ops);
      ADD_FAILURE() << "no error";
    } catch (const IoError& e) {
      EXPECT_NE(std::string(e.what()).find(dir.file("a").string()), std::string::npos) << e.what();
    }
    EXPECT_EQ(content(dir.file("a")), "head old");
    EXPECT_FALSE(fs::exists(dir.file("a.tmp")));
  }
}

TEST(AtomicFile, AFailedDirectorySyncThrowsWithTheNewFileInPlace) {
  const TempDir dir;
  FileOps ops = posix_ops;
  ops.sync_dir = [](const char*) {
    errno = EIO;
    return -1;
  };
  replace(dir.file("a"), " old");
  EXPECT_THROW(replace(dir.file("a"), " new", ops), IoError);
  EXPECT_EQ(content(dir.file("a")), "head new");
  EXPECT_FALSE(fs::exists(dir.file("a.tmp")));
}

TEST(AtomicFile, SyncsTheFileThenRenamesThenSyncsTheDirectory) {
  static std::string order;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
  order.clear();
  const FileOps ops{.write = posix_ops.write,
                    .sync =
                        [](int fd) {
                          order += "sync ";
                          return posix_ops.sync(fd);
                        },
                    .rename =
                        [](const char* from, const char* to) {
                          order += "rename ";
                          return posix_ops.rename(from, to);
                        },
                    .sync_dir =
                        [](const char* directory) {
                          order += "dir";
                          return posix_ops.sync_dir(directory);
                        }};
  const TempDir dir;
  replace(dir.file("a"), "", ops);
  EXPECT_EQ(order, "sync rename dir");
}

TEST(AtomicFile, BadTargetsThrowAndLeaveNothing) {
  const TempDir dir;
  EXPECT_THROW(replace(dir.file("missing/a"), ""), IoError);
  fs::create_directories(dir.file("d/inside"));
  EXPECT_THROW(replace(dir.file("d"), ""), IoError);
  EXPECT_TRUE(fs::exists(dir.file("d/inside")));
  EXPECT_FALSE(fs::exists(dir.file("d.tmp")));
}

TEST(AtomicFile, ReplacesASymlinkAndLeavesItsTarget) {
  const TempDir dir;
  std::ofstream(dir.file("target")) << "keep me";
  fs::create_symlink(dir.file("target"), dir.file("link"));
  replace(dir.file("link"), "");
  EXPECT_FALSE(fs::is_symlink(dir.file("link")));
  EXPECT_EQ(content(dir.file("target")), "keep me");
}

TEST(MapFile, MapsFilesAndRejectsEverythingElse) {
  const TempDir dir;
  std::ofstream(dir.file("a")) << "content";
  const Mapping m = map_file(dir.file("a"));
  ASSERT_EQ(m.get_deleter().bytes, 7U);
  EXPECT_EQ(std::span(m.get(), 7).back(), std::byte{'t'});
  std::ofstream(dir.file("empty")).flush();
  EXPECT_EQ(map_file(dir.file("empty")), nullptr);
  EXPECT_THROW((void)map_file(dir.file("missing")), IoError);
  EXPECT_THROW((void)map_file(dir.file(".")), IoError);
  ASSERT_EQ(::mkfifo(dir.file("pipe").c_str(), 0600), 0);
  EXPECT_THROW((void)map_file(dir.file("pipe")), IoError);
}

}  // namespace
