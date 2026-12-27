#pragma once

// A collection: an index whose acknowledged writes survive the end of the process (ADR 0015).
//
// One thread per collection does all the writing: it logs the waiting requests as a group, syncs
// the log, applies them to the index and acknowledges them. The same thread takes snapshots and
// compacts, so nothing else ever changes the index or the files.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "persist/posix_file.hpp"
#include "vindex/filter.hpp"
#include "vindex/index.hpp"
#include "wal.hpp"
#include "wal_format.hpp"

namespace vindex::server {

enum class Durability : std::uint8_t {
  durable,  // acknowledge after the sync
  fast,     // acknowledge before it: a power cut can lose the newest writes, a killed process can't
};

struct CollectionOptions {
  Durability mode = Durability::durable;
  /// durable: how long to wait for more requests before a sync. Requests that arrive while the
  /// thread is busy share the next sync even without this.
  std::chrono::milliseconds group_wait{0};
  /// fast: the longest time between two syncs while there is something to sync.
  std::chrono::milliseconds sync_interval{1000};
  /// Take a snapshot once this many points were upserted or removed since the last one.
  std::size_t snapshot_points = 100'000;
  /// Compact once this part of the stored vectors is removed ones.
  double compact_ratio = 0.2;
  std::size_t compact_threads = 1;
  /// Called with one line per event worth knowing, from the thread that opens the collection and
  /// later from the writing thread. Must not throw. Default: standard error.
  std::function<void(std::string_view)> log;
  /// The same for events an operator should look at, such as writes that stopped. Default: `log`.
  std::function<void(std::string_view)> warn;
  /// Called from the writing thread, for metrics and uploads: after each sync of the log, and after
  /// each new snapshot (its file, and how long it took). Once more after opening a collection, for
  /// the snapshot it was read from, without a time. Must not throw or call the collection.
  std::function<void(std::chrono::nanoseconds)> on_sync;
  std::function<void(const std::filesystem::path&, std::optional<std::chrono::nanoseconds>)>
      on_snapshot;
};

struct CollectionStats {
  std::size_t size = 0;
  std::size_t removed = 0;
  std::uint64_t last_lsn = 0;      // of the last request that was applied
  std::uint64_t snapshot_lsn = 0;  // of the newest snapshot
  std::uint64_t syncs = 0;         // of the log, since the collection was opened
  bool compacting = false;
  std::string
      stopped;  // why writes are refused until the collection is reopened; "" if they aren't
};

/// Any number of threads may use a Collection at once. Destroying it finishes the writes in
/// progress and syncs the log; no other call may be running then.
class Collection {
 public:
  /// Creates `directory`, whose parent must exist. Throws InvalidArgument (a bad parameter, or
  /// there is a collection already) or IoError. `ops` must outlive the collection.
  [[nodiscard]] static Collection create(const std::filesystem::path& directory,
                                         const IndexParams& params, CollectionOptions options = {},
                                         const persist::FileOps& ops = persist::posix_ops);

  /// Loads the newest good snapshot and repeats the logged writes after it. If only the log can't
  /// be written (a full disk), the collection opens with writes stopped.
  ///
  /// Throws IoError, or FormatError if the files are damaged in a way that could have lost
  /// acknowledged writes.
  [[nodiscard]] static Collection open(const std::filesystem::path& directory,
                                       CollectionOptions options = {},
                                       const persist::FileOps& ops = persist::posix_ops);

  /// Whether `directory` holds only what a create() or restore() that was cut short leaves behind.
  [[nodiscard]] static bool unfinished(const std::filesystem::path& directory);

  /// Makes a collection from a copy of a snapshot, whose name must still be `snapshot-<lsn>.vidx`.
  /// It has no log of later writes, which open() would refuse as lost. `directory` as for create().
  /// Throws InvalidArgument, IoError or FormatError.
  static void restore(const std::filesystem::path& snapshot, const std::filesystem::path& directory,
                      const persist::FileOps& ops = persist::posix_ops);

  Collection(const Collection&) = delete;
  Collection& operator=(const Collection&) = delete;
  Collection(Collection&&) = delete;
  Collection& operator=(Collection&&) = delete;
  ~Collection();

  /// Stores the points, replacing those with the same ids; the last one wins if an id is repeated.
  /// Returns once they are acknowledged. After a crash either all of them are there or none, but a
  /// search that runs at the same time can see some of them, and can miss one that is being
  /// replaced.
  ///
  /// Nothing is stored if this throws InvalidArgument, CollectionFull, Unavailable or IoError (the
  /// log couldn't be written, for example because the disk is full). After WritesStopped the
  /// points may or may not be there when the collection is opened again.
  void upsert(Upsert points);

  /// Removes the points with these ids; the others are ignored. Otherwise like upsert().
  void remove(Remove ids);

  /// See Index::search and Index::search_filtered.
  [[nodiscard]] std::vector<Neighbor> search(std::span<const float> query, std::size_t k,
                                             std::size_t ef, const Filter& filter = {}) const;
  /// The same, with the counts of Index::search_with_stats.
  [[nodiscard]] SearchWithStats search_with_stats(std::span<const float> query, std::size_t k,
                                                  std::size_t ef, const Filter& filter = {}) const;

  /// Takes a snapshot now, unless nothing was written since the last one. Throws IoError or
  /// WritesStopped.
  void snapshot();

  [[nodiscard]] CollectionStats stats() const;
  [[nodiscard]] IndexParams params() const;
  /// See Index::stats. O(size).
  [[nodiscard]] IndexStats index_stats() const;
  /// See Index::memory.
  [[nodiscard]] IndexMemory memory() const;

 private:
  using Clock = std::chrono::steady_clock;
  struct Pending;  // a request that waits for the writing thread
  struct Opened;   // what create() and open() hand to the constructor

  Collection(Opened opened, CollectionOptions options, const persist::FileOps& ops);

  void submit(std::unique_ptr<Pending> pending);
  [[nodiscard]] std::shared_ptr<Index> index() const;

  // Everything below runs on the writing thread.
  void run() noexcept;
  using Group = std::vector<std::unique_ptr<Pending>>;
  [[nodiscard]] Group next_group();
  void write(std::span<const std::unique_ptr<Pending>> group);
  void write_together(std::span<const std::unique_ptr<Pending>> requests);
  [[nodiscard]] bool fits(const Pending& pending, std::size_t slots_taken);
  void sync();
  void stop(const std::string& reason);
  void check_not_stopped() const;
  void maintain();
  void take_snapshot();
  void start_segment(std::uint64_t lsn);
  void delete_old_files();
  void compact();
  void log(const std::string& line) const;
  void warn(const std::string& line) const;

  std::filesystem::path directory_;
  CollectionOptions options_;
  const persist::FileOps& ops_;
  persist::FileLock lock_;

  // Only the writing thread uses these.
  std::unique_ptr<WalWriter> wal_;         // null once writes are stopped
  std::size_t points_since_snapshot_ = 0;  // or since the last failed attempt
  bool compaction_wanted_ = false;         // an upsert needed the slots of removed vectors
  Clock::time_point compact_after_;        // not before this time
  Clock::time_point last_sync_ = Clock::now();

  std::atomic<std::uint64_t> last_lsn_;
  std::atomic<std::uint64_t> snapshot_lsn_;
  std::atomic<std::uint64_t> syncs_ = 0;

  mutable std::mutex index_mutex_;  // for the pointer, not for the index
  std::shared_ptr<Index> index_;

  mutable std::mutex mutex_;  // for the rest
  std::condition_variable wake_;
  std::deque<std::unique_ptr<Pending>> queue_;
  bool compacting_ = false;
  bool closing_ = false;
  std::optional<std::string> stopped_;

  std::thread writer_;  // last: it uses everything above
};

}  // namespace vindex::server
