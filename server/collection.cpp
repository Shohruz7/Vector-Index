#include "collection.hpp"

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <format>
#include <future>
#include <limits>
#include <system_error>
#include <utility>
#include <variant>

#include "errors.hpp"
#include "index_core.hpp"
#include "vindex/error.hpp"

namespace vindex::server {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t max_group_requests = 1024;
constexpr std::size_t max_group_bytes = std::size_t{16} << 20U;
constexpr std::chrono::minutes compact_retry{1};

std::size_t free_slots(const Index& index) {
  return index.capacity() - index.size() - index.removed();
}

void apply_request(Index& index, const Request& request) {
  if (const auto* ids = std::get_if<Remove>(&request)) {
    for (const std::uint64_t id : *ids) {
      (void)index.remove(id);
    }
    return;
  }
  for (const Point& p : std::get<Upsert>(request)) {
    (void)index.remove(p.id);
    index.add(p.vector, p.id, p.tags);
  }
}

/// An absolute path that doesn't end in a slash, so that its parent is the directory around it.
fs::path normal_path(const fs::path& directory) {
  std::error_code error;
  const fs::path path = fs::absolute(directory, error).lexically_normal();
  if (error) {
    throw IoError(std::format("{}: {}", directory.string(), error.message()));
  }
  return path.has_filename() ? path : path.parent_path();
}

/// Throws InvalidArgument if `path` holds more than an unfinished write_new() leaves behind.
void check_unused(const fs::path& path, std::uint64_t first_lsn) {
  try {
    for (const auto& entry : fs::directory_iterator(path)) {
      const std::string name = entry.path().filename().string();
      // write_new() writes the snapshot last, so without one there is at most an empty log.
      if (name != "LOCK" && !name.ends_with(".tmp") &&
          (name != segment_name(first_lsn) || entry.file_size() != segment_header_bytes)) {
        throw InvalidArgument(std::format("{}: there is already a collection or another file ({})",
                                          path.string(), name));
      }
    }
  } catch (const fs::filesystem_error& e) {
    throw IoError(
        std::format("{}: can't list the directory: {}", path.string(), e.code().message()));
  }
}

/// Writes the files of a new collection with the contents of `index`, as of `lsn`.
persist::FileLock write_new(const fs::path& path, const Index& index, std::uint64_t lsn,
                            const persist::FileOps& ops) {
  std::error_code error;
  fs::create_directory(path, error);
  if (error) {
    throw IoError(
        std::format("{}: can't create the directory: {}", path.string(), error.message()));
  }
  persist::FileLock lock(path / "LOCK");
  check_unused(path, lsn + 1);
  write_segment(path, lsn + 1, {}, ops);
  if (ops.sync_dir(path.parent_path().c_str()) != 0) {
    persist::detail::fail("directory sync", path.parent_path(), errno);
  }
  index.save(path / snapshot_name(lsn));  // last: with it, the collection exists
  return lock;
}

/// Deletes what a kill left behind while a snapshot or segment was written. Their names are rarely
/// used again, so nothing would replace them, and a snapshot can be large.
void delete_unfinished(const fs::path& path) {
  for (const std::string& name : persist::list_directory(path)) {
    if (name.ends_with(".vidx.tmp") || name.ends_with(".log.tmp")) {
      std::error_code ignored;  // it only costs space
      (void)fs::remove(path / name, ignored);
    }
  }
}

std::size_t points_in(const Request& request) {
  return std::visit([](const auto& items) { return items.size(); }, request);
}

void write_log(const CollectionOptions& options, const fs::path& directory, std::string_view line) {
  const std::string text = std::format("{}: {}", directory.string(), line);
  if (options.log) {
    options.log(text);
  } else {
    (void)std::fputs((text + "\n").c_str(), stderr);
  }
}

void write_warning(const CollectionOptions& options, const fs::path& directory,
                   std::string_view line) {
  if (options.warn) {
    options.warn(std::format("{}: {}", directory.string(), line));
  } else {
    write_log(options, directory, line);
  }
}

}  // namespace

struct Collection::Pending {
  bool snapshot = false;  // take a snapshot; no request then
  Request request;
  std::vector<std::byte> payload;
  std::promise<void> done;
  bool answered = false;

  void answer() {
    answered = true;
    done.set_value();
  }
  void refuse(const std::exception_ptr& error) {
    if (!std::exchange(answered, true)) {
      done.set_exception(error);
    }
  }
};

struct Collection::Opened {
  fs::path directory;
  persist::FileLock lock;
  std::shared_ptr<Index> index;
  std::unique_ptr<WalWriter> wal;
  std::uint64_t last_lsn = 0;
  std::uint64_t snapshot_lsn = 0;
  std::size_t points_since_snapshot = 0;
  std::optional<std::string> stopped;
};

Collection Collection::create(const fs::path& directory, const IndexParams& params,
                              CollectionOptions options, const persist::FileOps& ops) {
  auto index = std::make_shared<Index>(params);  // first: it checks the parameters
  const fs::path path = normal_path(directory);
  persist::FileLock lock = write_new(path, *index, 0, ops);
  auto wal = std::make_unique<WalWriter>(path, 1, ops);
  return {Opened{.directory = path,
                 .lock = std::move(lock),
                 .index = std::move(index),
                 .wal = std::move(wal),
                 .stopped = {}},
          std::move(options), ops};
}

bool Collection::unfinished(const fs::path& directory) {
  for (const std::string& name : persist::list_directory(directory)) {
    std::error_code error;
    const bool empty_segment = name.starts_with("wal-") && name.ends_with(".log") &&
                               fs::file_size(directory / name, error) == segment_header_bytes;
    if (name != "LOCK" && !name.ends_with(".tmp") && !empty_segment) {
      return false;
    }
  }
  return true;
}

void Collection::restore(const fs::path& snapshot, const fs::path& directory,
                         const persist::FileOps& ops) {
  const auto lsn = snapshot_lsn(snapshot.filename().string());
  if (!lsn || *lsn == std::numeric_limits<std::uint64_t>::max()) {
    throw InvalidArgument(
        std::format("{}: the name must be snapshot-<lsn>.vidx, as it was", snapshot.string()));
  }
  const Index index = Index::load(snapshot);
  if (index.quantized()) {
    throw InvalidArgument(
        std::format("{}: a quantized index can't take writes", snapshot.string()));
  }
  (void)write_new(normal_path(directory), index, *lsn, ops);
}

Collection Collection::open(const fs::path& directory, CollectionOptions options,
                            const persist::FileOps& ops) {
  const fs::path path = normal_path(directory);
  const auto log = [&](const std::string& line) { write_log(options, path, line); };
  std::error_code no_directory;
  if (!fs::is_directory(path, no_directory)) {
    throw IoError(std::format("{}: no such collection", path.string()));
  }
  Opened opened{.directory = path,
                .lock = persist::FileLock(path / "LOCK"),
                .index = nullptr,
                .wal = nullptr,
                .stopped = {}};
  const CollectionFiles files = list_files(path);

  std::vector<fs::path> damaged;
  std::string problems;
  for (auto lsn = files.snapshots.rbegin(); lsn != files.snapshots.rend() && !opened.index; ++lsn) {
    const fs::path file = path / snapshot_name(*lsn);
    try {
      opened.index = std::make_shared<Index>(Index::load(file));
      opened.snapshot_lsn = *lsn;
    } catch (const FormatError& e) {  // anything else says nothing about the file
      write_warning(options, path, std::format("damaged snapshot: {}", e.what()));
      problems += std::format("; {}", e.what());
      damaged.push_back(file);
    }
  }
  if (!opened.index) {
    throw FormatError(std::format("{}: no usable snapshot{}", path.string(), problems));
  }

  // Repeat the log after the snapshot. Every segment is there, up to the last.
  Index* index = opened.index.get();
  std::uint64_t next = opened.snapshot_lsn + 1;
  auto segment = std::ranges::find(files.segments, next);
  if (segment == files.segments.end()) {
    throw FormatError(std::format("{}: {} is missing", path.string(), segment_name(next)));
  }
  persist::Mapping last_file;
  std::size_t last_valid = 0;
  for (; segment != files.segments.end(); ++segment) {
    if (*segment != next) {
      throw FormatError(std::format("{}: {} is missing, but {} exists", path.string(),
                                    segment_name(next), segment_name(*segment)));
    }
    const fs::path file = path / segment_name(*segment);
    last_file = persist::map_file(file);
    SegmentReader reader(std::span(last_file.get(), last_file.get_deleter().bytes), file.string(),
                         next, index->dims(), segment + 1 == files.segments.end());
    while (const auto record = reader.next()) {
      const std::size_t points = points_in(record->request);
      // The snapshot can be older than a compaction that made room for this write.
      if (std::holds_alternative<Upsert>(record->request) && points > free_slots(*index)) {
        opened.index = std::make_shared<Index>(index->compacted(options.compact_threads));
        index = opened.index.get();
        if (points > free_slots(*index)) {
          throw FormatError(std::format("{}: record {} doesn't fit in the collection",
                                        file.string(), record->lsn));
        }
      }
      apply_request(*index, record->request);
      opened.points_since_snapshot += points;
    }
    if (reader.torn_bytes() != 0) {
      log(std::format("dropped {} bytes of an unfinished write at byte {} of {}",
                      reader.torn_bytes(), reader.valid_bytes(), file.string()));
    }
    next = reader.next_lsn();
    last_valid = reader.valid_bytes();
  }
  opened.last_lsn = next - 1;
  delete_unfinished(path);

  // Write the last segment again, without a torn end. Its records can be readable from memory
  // without being on the disk, after a sync that failed; syncing the same file again might not
  // write them.
  try {
    const std::uint64_t first = files.segments.back();
    write_segment(path, first, std::span(last_file.get(), last_valid).subspan(segment_header_bytes),
                  ops);
    opened.wal = std::make_unique<WalWriter>(path, first, ops);
    // Now that the older snapshot has proved good: the damaged ones must not count as one of the
    // two that are kept.
    for (const fs::path& file : damaged) {
      if (ops.rename(file.c_str(), (file.string() + ".damaged").c_str()) != 0) {
        persist::detail::fail("rename", file, errno);
      }
    }
  } catch (const IoError& e) {
    opened.stopped = e.what();
    write_warning(options, path, std::format("opened for searches only: {}", e.what()));
  }
  return {std::move(opened), std::move(options), ops};
}

Collection::Collection(Opened opened, CollectionOptions options, const persist::FileOps& ops)
    : directory_(std::move(opened.directory)),
      options_(std::move(options)),
      ops_(ops),
      lock_(std::move(opened.lock)),
      wal_(std::move(opened.wal)),
      points_since_snapshot_(opened.points_since_snapshot),
      last_lsn_(opened.last_lsn),
      snapshot_lsn_(opened.snapshot_lsn),
      index_(std::move(opened.index)),
      stopped_(std::move(opened.stopped)),
      writer_([this] { run(); }) {}

Collection::~Collection() {
  {
    const std::scoped_lock lock(mutex_);
    closing_ = true;
  }
  wake_.notify_all();
  writer_.join();
}

void Collection::log(const std::string& line) const { write_log(options_, directory_, line); }

void Collection::warn(const std::string& line) const { write_warning(options_, directory_, line); }

// ---- callers ----

void Collection::upsert(Upsert points) {
  const std::size_t dims = index()->dims();
  for (const Point& p : points) {
    detail::check_vector(p.vector, dims, "Collection::upsert");
    if (p.id == no_label) {
      throw InvalidArgument("Collection::upsert: id UINT64_MAX is reserved");
    }
  }
  if (points.empty()) {
    return;
  }
  auto pending = std::make_unique<Pending>();
  pending->request = std::move(points);
  pending->payload = encode_payload(pending->request);
  submit(std::move(pending));
}

void Collection::remove(Remove ids) {
  if (std::ranges::find(ids, no_label) != ids.end()) {
    throw InvalidArgument("Collection::remove: id UINT64_MAX is reserved");
  }
  if (ids.empty()) {
    return;
  }
  auto pending = std::make_unique<Pending>();
  pending->request = std::move(ids);
  pending->payload = encode_payload(pending->request);
  submit(std::move(pending));
}

void Collection::snapshot() {
  auto pending = std::make_unique<Pending>();
  pending->snapshot = true;
  submit(std::move(pending));
}

void Collection::submit(std::unique_ptr<Pending> pending) {
  if (pending->payload.size() > std::numeric_limits<std::uint32_t>::max()) {
    throw InvalidArgument("Collection: the request is larger than 4 GiB");
  }
  // Shared, so that it is held until this function returns: see below.
  const std::shared_future<void> done = pending->done.get_future().share();
  {
    const std::scoped_lock lock(mutex_);
    if (stopped_) {
      throw WritesStopped(*stopped_);
    }
    if (compacting_ && !pending->snapshot) {
      throw Unavailable("the collection is being compacted");
    }
    queue_.push_back(std::move(pending));
  }
  wake_.notify_all();
  // Throws a copy of the writing thread's exception. The original is counted inside the C++
  // library, where ThreadSanitizer can't see that the last reader comes before the end of the
  // object. `done` makes that order visible, but only for what happens in here.
  try {
    done.get();
  } catch (const WritesStopped& e) {
    throw WritesStopped(std::string(e.what()));
  } catch (const Unavailable& e) {
    throw Unavailable(std::string(e.what()));
  } catch (const CollectionFull& e) {
    throw CollectionFull(std::string(e.what()));
  } catch (const InvalidArgument& e) {
    throw InvalidArgument(std::string(e.what()));
  } catch (const IoError& e) {
    throw IoError(std::string(e.what()));
  }
}

std::shared_ptr<Index> Collection::index() const {
  const std::scoped_lock lock(index_mutex_);
  return index_;
}

std::vector<Neighbor> Collection::search(std::span<const float> query, std::size_t k,
                                         std::size_t ef, const Filter& filter) const {
  const std::shared_ptr<const Index> current = index();  // keeps it alive during a compaction
  return filter.empty() ? current->search(query, k, ef)
                        : current->search_filtered(query, k, ef, filter);
}

SearchWithStats Collection::search_with_stats(std::span<const float> query, std::size_t k,
                                              std::size_t ef, const Filter& filter) const {
  const std::shared_ptr<const Index> current = index();
  return filter.empty() ? current->search_with_stats(query, k, ef)
                        : current->search_filtered_with_stats(query, k, ef, filter);
}

IndexParams Collection::params() const { return index()->params(); }

IndexStats Collection::index_stats() const { return index()->stats(); }

IndexMemory Collection::memory() const { return index()->memory(); }

CollectionStats Collection::stats() const {
  const std::shared_ptr<const Index> current = index();
  CollectionStats s{.size = current->size(),
                    .removed = current->removed(),
                    .last_lsn = last_lsn_,
                    .snapshot_lsn = snapshot_lsn_,
                    .syncs = syncs_,
                    .compacting = false,
                    .stopped = {}};
  const std::scoped_lock lock(mutex_);
  s.compacting = compacting_;
  s.stopped = stopped_.value_or("");
  return s;
}

// ---- the writing thread ----

void Collection::run() noexcept {
  bool first = true;
  while (true) {
    Group group;
    try {
      if (std::exchange(first, false)) {
        // The program may have ended before the snapshot was copied elsewhere. LSN 0 is empty.
        if (options_.on_snapshot && snapshot_lsn_ > 0) {
          options_.on_snapshot(directory_ / snapshot_name(snapshot_lsn_), std::nullopt);
        }
        maintain();  // a long log was repeated, perhaps: don't wait for the next write
      }
      group = next_group();
      if (group.empty() && (wal_ == nullptr || wal_->synced())) {
        return;  // closing, and nothing left to do
      }
      if (group.empty()) {
        sync();
      } else if (!group.front()->snapshot) {
        write(group);
      } else {
        take_snapshot();
        group.front()->answer();
      }
      maintain();
    } catch (...) {
      for (const auto& pending : group) {
        pending->refuse(std::current_exception());
      }
    }
  }
}

// The next requests, in order: either one snapshot, or only writes. Empty if the log is due for a
// sync, or if there is nothing left to do before closing.
Collection::Group Collection::next_group() {
  std::unique_lock lock(mutex_);
  const auto has_work = [&] { return !queue_.empty() || closing_; };
  if (wal_ != nullptr && !wal_->synced()) {
    const Clock::time_point due = last_sync_ + options_.sync_interval;
    if (Clock::now() >= due || !wake_.wait_until(lock, due, has_work)) {
      return {};
    }
  } else {
    wake_.wait(lock, has_work);
  }
  if (options_.mode == Durability::durable && options_.group_wait.count() > 0 && !queue_.empty() &&
      !queue_.front()->snapshot) {
    (void)wake_.wait_for(lock, options_.group_wait,
                         [&] { return closing_ || queue_.size() >= max_group_requests; });
  }
  Group group;
  group.reserve(std::min(queue_.size(), max_group_requests));  // so that nothing below can throw
  std::size_t bytes = 0;
  while (!queue_.empty() && group.size() < max_group_requests) {
    const Pending& next = *queue_.front();
    if (!group.empty() && (next.snapshot || bytes + next.payload.size() > max_group_bytes)) {
      break;
    }
    bytes += next.payload.size();
    group.push_back(std::move(queue_.front()));
    queue_.pop_front();
    if (group.front()->snapshot) {
      break;
    }
  }
  return group;
}

// Answers every request, except that those without an answer when this throws get its exception.
void Collection::write(std::span<const std::unique_ptr<Pending>> group) {
  check_not_stopped();
  while (!group.empty()) {
    // As many as fit for certain. How many slots a later one needs is only known once these are
    // applied, because they may replace or remove vectors.
    std::size_t n = 0;
    std::size_t slots = 0;
    while (n < group.size() && fits(*group[n], slots)) {
      slots += std::holds_alternative<Upsert>(group[n]->request) ? points_in(group[n]->request) : 0;
      ++n;
    }
    if (n > 0) {
      write_together(group.first(n));
      group = group.subspan(n);
      continue;
    }
    const std::size_t points = points_in(group.front()->request);
    if (points <= index_->capacity() - index_->size()) {
      compaction_wanted_ = true;
      group.front()->refuse(std::make_exception_ptr(
          Unavailable("the collection must be compacted before this write fits")));
    } else {
      group.front()->refuse(std::make_exception_ptr(
          CollectionFull(std::format("{} points don't fit: {} of {} are stored", points,
                                     index_->size(), index_->capacity()))));
    }
    group = group.subspan(1);
  }
}

bool Collection::fits(const Pending& pending, std::size_t slots_taken) {
  return !std::holds_alternative<Upsert>(pending.request) ||
         points_in(pending.request) <= free_slots(*index_) - slots_taken;
}

void Collection::write_together(std::span<const std::unique_ptr<Pending>> requests) {
  std::vector<std::byte> records;
  std::uint64_t lsn = last_lsn_;
  for (const auto& pending : requests) {
    append_record(records, ++lsn, pending->request, pending->payload);
  }
  try {
    wal_->append(records);
  } catch (const IoError&) {
    throw;  // the log is unchanged
  } catch (const std::exception& e) {
    wal_.reset();  // see stop()
    stop(e.what());
    throw WritesStopped(e.what());
  }
  if (options_.mode == Durability::durable) {
    sync();
  }
  for (const auto& pending : requests) {
    try {
      apply_request(*index_, pending->request);
    } catch (const std::exception& e) {  // out of memory: everything else was checked before
      wal_.reset();                      // see stop()
      const std::string reason = std::format("can't apply a logged write: {}", e.what());
      stop(reason);
      throw WritesStopped(reason);
    }
    points_since_snapshot_ += points_in(pending->request);
    ++last_lsn_;
    pending->answer();
  }
}

void Collection::sync() {
  const bool needed = !wal_->synced();
  const Clock::time_point start = Clock::now();
  try {
    wal_->sync();
  } catch (const std::exception& e) {
    wal_.reset();  // see stop()
    stop(e.what());
    throw WritesStopped(e.what());
  }
  ++syncs_;
  last_sync_ = Clock::now();
  if (needed && options_.on_sync) {
    options_.on_sync(last_sync_ - start);
  }
}

// The log and the index may differ, or the log and the disk. Only opening the collection again can
// tell. Without wal_ nothing can be written, so callers reset it before they do anything that could
// fail, such as making the string for `reason`.
void Collection::stop(const std::string& reason) {
  assert(wal_ == nullptr);
  std::deque<std::unique_ptr<Pending>> waiting;
  {
    const std::scoped_lock lock(mutex_);
    stopped_ = reason;
    waiting.swap(queue_);
  }
  for (const auto& pending : waiting) {
    pending->refuse(std::make_exception_ptr(WritesStopped(reason)));
  }
  warn(std::format("writes stopped: {}", reason));
}

void Collection::check_not_stopped() const {
  if (wal_ == nullptr) {
    const std::scoped_lock lock(mutex_);
    throw WritesStopped(stopped_.value_or("an earlier write failed"));
  }
}

void Collection::maintain() {
  if (wal_ == nullptr) {
    return;
  }
  if (points_since_snapshot_ >= options_.snapshot_points) {
    try {
      take_snapshot();
    } catch (const std::exception& e) {
      points_since_snapshot_ = 0;  // don't try again on every write
      warn(std::format("no snapshot: {}", e.what()));
      return;
    }
  }
  const auto removed = static_cast<double>(index_->removed());
  const double stored = removed + static_cast<double>(index_->size());
  if ((compaction_wanted_ || (removed > 0 && removed >= options_.compact_ratio * stored)) &&
      Clock::now() >= compact_after_) {
    compact();
  }
}

void Collection::take_snapshot() {
  check_not_stopped();
  const std::uint64_t lsn = last_lsn_;
  if (lsn == snapshot_lsn_) {
    return;
  }
  log(std::format("snapshot {}: started", lsn));
  const Clock::time_point start = Clock::now();
  // Before the snapshot, which must never be ahead of the log.
  sync();
  if (wal_->segment_lsn() != lsn + 1) {  // it is after a failed attempt
    start_segment(lsn + 1);
  }
  index_->save(directory_ / snapshot_name(lsn));
  snapshot_lsn_ = lsn;
  points_since_snapshot_ = 0;
  try {
    delete_old_files();
  } catch (const IoError& e) {  // the snapshot is good, and the next one tries again
    warn(std::format("old files are still there: {}", e.what()));
  }
  log(std::format("snapshot {}: done", lsn));
  if (options_.on_snapshot) {
    options_.on_snapshot(directory_ / snapshot_name(lsn), Clock::now() - start);
  }
}

void Collection::start_segment(std::uint64_t lsn) {
  // Writes are stopped, whatever fails here, unless it is certain that the old segment is still
  // the last one.
  std::unique_ptr<WalWriter> old = std::exchange(wal_, nullptr);
  try {
    write_segment(directory_, lsn, {}, ops_);
    wal_ = std::make_unique<WalWriter>(directory_, lsn, ops_);
  } catch (const std::exception& e) {
    std::error_code error;
    if (fs::exists(directory_ / segment_name(lsn), error) || error) {
      // Records must go there now, but it may not be on the disk, or can't be opened.
      stop(e.what());
      throw WritesStopped(e.what());
    }
    wal_ = std::move(old);
    throw;
  }
}

// Keeps two snapshots, and the log back to the older one: if the newest turns out to be damaged,
// the older one and the log still give the same contents.
void Collection::delete_old_files() {
  const CollectionFiles files = list_files(directory_);
  if (files.snapshots.size() < 2) {
    return;
  }
  const auto remove_file = [&](const std::string& name) {
    std::error_code error;
    if (!fs::remove(directory_ / name, error) && error) {
      warn(std::format("can't delete {}: {}", name, error.message()));
    }
  };
  // Snapshots first, so that none is ever without its log.
  for (std::size_t i = 0; i + 2 < files.snapshots.size(); ++i) {
    remove_file(snapshot_name(files.snapshots[i]));
  }
  const std::uint64_t first_needed = files.snapshots[files.snapshots.size() - 2] + 1;
  for (std::size_t i = 0; i + 1 < files.segments.size(); ++i) {
    if (files.segments[i + 1] <= first_needed) {
      remove_file(segment_name(files.segments[i]));
    }
  }
}

void Collection::compact() {
  // Whatever fails below, writes must be accepted again afterwards.
  struct Finish {
    Collection* self;
    explicit Finish(Collection* collection) : self(collection) {}
    Finish(const Finish&) = delete;
    Finish& operator=(const Finish&) = delete;
    Finish(Finish&&) = delete;
    Finish& operator=(Finish&&) = delete;
    ~Finish() {
      const std::scoped_lock lock(self->mutex_);
      self->compacting_ = false;
    }
  };
  const Finish finish(this);
  Group waiting;
  {
    const std::scoped_lock lock(mutex_);
    waiting.reserve(queue_.size());
    compacting_ = true;
    for (auto& pending : queue_) {
      if (!pending->snapshot) {
        waiting.push_back(std::move(pending));
      }
    }
    std::erase(queue_, nullptr);
  }
  for (const auto& pending : waiting) {
    pending->refuse(std::make_exception_ptr(Unavailable("the collection is being compacted")));
  }
  log("compaction: started");
  try {
    auto fresh = std::make_shared<Index>(index_->compacted(options_.compact_threads));
    {
      const std::scoped_lock lock(index_mutex_);
      index_.swap(fresh);
    }
    compaction_wanted_ = false;
    log("compaction: done");
  } catch (const std::exception& e) {
    compact_after_ = Clock::now() + compact_retry;
    warn(std::format("compaction failed: {}", e.what()));
  }
}

}  // namespace vindex::server
