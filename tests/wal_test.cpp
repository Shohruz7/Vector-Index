// Writing the log, with every system call failing once (ADR 0015).
#include "wal.hpp"

#include <gtest/gtest.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

#include "errors.hpp"
#include "index_files.hpp"
#include "persist/posix_file.hpp"
#include "temp_dir.hpp"
#include "vindex/error.hpp"
#include "wal_format.hpp"

namespace {

namespace fs = std::filesystem;
using vindex::IoError;
using vindex::persist::FileOps;
using vindex::persist::posix_ops;
using vindex::server::append_record;
using vindex::server::CollectionFiles;
using vindex::server::encode_payload;
using vindex::server::list_files;
using vindex::server::Remove;
using vindex::server::segment_name;
using vindex::server::SegmentReader;
using vindex::server::snapshot_name;
using vindex::server::WalWriter;
using vindex::server::write_segment;
using vindex::server::WritesStopped;
using vindex::test::read_bytes;
using vindex::test::TempDir;

using Bytes = std::vector<std::byte>;

Bytes record(std::uint64_t lsn) {
  Bytes out;
  append_record(out, lsn, Remove{lsn}, encode_payload(Remove{lsn}));
  return out;
}

std::size_t records_in(const fs::path& path, std::uint64_t first) {
  const Bytes bytes = read_bytes(path);
  SegmentReader reader(bytes, path.string(), first, 1, false);
  std::size_t n = 0;
  while (reader.next()) {
    ++n;
  }
  return n;
}

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): FileOps takes no context
int writes_until_full = 0;
std::string calls;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

/// Writes one byte per call, and fails when writes_until_full reaches 0.
FileOps filling_disk() {
  FileOps ops = posix_ops;
  ops.write = [](int fd, const void* data, std::size_t) -> ssize_t {
    if (writes_until_full == 0) {
      errno = ENOSPC;
      return -1;
    }
    --writes_until_full;
    return posix_ops.write(fd, data, 1);
  };
  ops.sync = [](int fd) {
    calls += "sync ";
    return posix_ops.sync(fd);
  };
  ops.truncate = [](int fd, off_t size) {
    calls += "truncate ";
    return posix_ops.truncate(fd, size);
  };
  return ops;
}

TEST(WalFiles, ListsOnlyExactNamesInOrder) {
  const TempDir dir;
  constexpr auto max = std::numeric_limits<std::uint64_t>::max();
  for (const std::string& name :
       {snapshot_name(10), snapshot_name(9), segment_name(max), segment_name(1),
        std::string("LOCK"), segment_name(5) + ".tmp", snapshot_name(7) + ".damaged",
        std::string("wal-5.log"), std::string("wal-99999999999999999999.log"),
        std::string("wal-0000000000000000000x.log")}) {
    std::ofstream(dir.file(name)) << "x";
  }
  const CollectionFiles files = list_files(dir.file("."));
  EXPECT_EQ(files.snapshots, (std::vector<std::uint64_t>{9, 10}));
  EXPECT_EQ(files.segments, (std::vector<std::uint64_t>{1, max}));
  EXPECT_THROW((void)list_files(dir.file("missing")), IoError);
}

TEST(WalWriter, AppendsToASegment) {
  const TempDir dir;
  write_segment(dir.file("."), 5, record(5), posix_ops);
  WalWriter wal(dir.file("."), 5, posix_ops);
  EXPECT_TRUE(wal.synced());
  wal.append(record(6));
  EXPECT_FALSE(wal.synced());
  wal.sync();
  EXPECT_TRUE(wal.synced());
  EXPECT_EQ(records_in(dir.file(segment_name(5)), 5), 2U);
}

TEST(WalWriter, AFullDiskLeavesNoPartialRecordAtAnyByte) {
  const TempDir dir;
  const FileOps ops = filling_disk();
  const Bytes next = record(2);
  for (std::size_t n = 0; n < next.size(); ++n) {
    write_segment(dir.file("."), 1, record(1), posix_ops);
    const Bytes before = read_bytes(dir.file(segment_name(1)));
    WalWriter wal(dir.file("."), 1, ops);
    writes_until_full = static_cast<int>(n);
    calls.clear();
    ASSERT_THROW(wal.append(next), IoError) << n;
    ASSERT_EQ(calls, "truncate sync ") << n;  // synced before the caller hears of it
    ASSERT_EQ(read_bytes(dir.file(segment_name(1))), before) << n;
    writes_until_full = 1000;  // there is space again
    wal.append(next);
    ASSERT_EQ(records_in(dir.file(segment_name(1)), 1), 2U) << n;
  }
}

TEST(WalWriter, StopsIfAFailedWriteCannotBeUndone) {
  const TempDir dir;
  write_segment(dir.file("."), 1, {}, posix_ops);
  FileOps no_truncate = filling_disk();
  no_truncate.truncate = [](int, off_t) {
    errno = EIO;
    return -1;
  };
  FileOps no_sync = filling_disk();
  no_sync.sync = [](int) {
    errno = EIO;
    return -1;
  };
  for (const FileOps& ops : {no_truncate, no_sync}) {
    WalWriter wal(dir.file("."), 1, ops);
    writes_until_full = 3;
    EXPECT_THROW(wal.append(record(1)), WritesStopped);
  }
  WalWriter wal(dir.file("."), 1, no_sync);
  writes_until_full = 1000;
  wal.append(record(1));
  EXPECT_THROW(wal.sync(), WritesStopped);
}

}  // namespace
