#include "persist/index_file.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <format>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <variant>

#include "graph/visited.hpp"
#include "index_core.hpp"
#include "persist/crc32c.hpp"
#include "vindex/error.hpp"

namespace vindex::persist {

namespace {

constexpr std::size_t word = sizeof(std::uint32_t);

bool all_zero(std::span<const std::byte> bytes) {
  return std::cmp_equal(std::ranges::count(bytes, std::byte{0}), bytes.size());
}

/// Writes the sections one after another, each at its place in the layout, and fills in their CRCs.
class SectionWriter {
 public:
  SectionWriter(AtomicFile& file, Header& header) : file_(file), header_(header) {
    buffer_.reserve(buffer_bytes);
    file_.write(std::array<std::byte, header_bytes>{});  // the real one comes last
  }

  SectionWriter(const SectionWriter&) = delete;
  SectionWriter& operator=(const SectionWriter&) = delete;
  SectionWriter(SectionWriter&&) = delete;
  SectionWriter& operator=(SectionWriter&&) = delete;
  ~SectionWriter() = default;

  /// Runs `fill`, which must add exactly the section's length.
  template <class Fill>
  void section(SectionId id, const Fill& fill) {
    const auto s = std::ranges::find(header_.sections, id, &Section::id);
    assert(s != header_.sections.end() && s->offset >= end_ &&
           s->offset - end_ < section_alignment);
    file_.write(std::span(zeros).first(static_cast<std::size_t>(s->offset - end_)));
    end_ = s->offset;
    crc_ = 0;
    fill();
    flush();
    assert(end_ == s->offset + s->length);
    s->crc = crc_;
  }

  template <class T>
  void add(T value) {
    if (buffer_.size() + sizeof(T) > buffer_bytes) {
      flush();
    }
    const std::size_t at = buffer_.size();
    buffer_.resize(at + sizeof(T));
    put(std::span(buffer_), at, value);
  }

  void add_all(std::span<const std::byte> bytes) {
    flush();
    // In pieces, so that each is still in the CPU's cache when it is written after its checksum.
    while (!bytes.empty()) {
      const auto piece = bytes.first(std::min(bytes.size(), buffer_bytes));
      emit(piece);
      bytes = bytes.subspan(piece.size());
    }
  }

 private:
  static constexpr std::size_t buffer_bytes = std::size_t{1} << 20U;
  static constexpr std::array<std::byte, section_alignment> zeros{};

  void emit(std::span<const std::byte> bytes) {
    crc_ = crc32c(bytes, crc_);
    file_.write(bytes);
    end_ += bytes.size();
  }
  void flush() {
    emit(buffer_);
    buffer_.clear();
  }

  AtomicFile& file_;
  Header& header_;
  std::vector<std::byte> buffer_;
  std::uint64_t end_ = header_bytes;
  std::uint32_t crc_ = 0;
};

std::uint64_t tag_bytes(const filter::TagIndex& tags) {
  constexpr std::uint64_t number = sizeof(std::uint64_t);
  std::uint64_t n = number;
  tags.for_each([&](const std::string& key, const TagValue& value, const filter::IdSet& ids) {
    const auto* text = std::get_if<std::string>(&value);
    n += number + key.size() + 1 + number + (text != nullptr ? text->size() : 0) + number +
         (ids.size() * word);
  });
  return n;
}

}  // namespace

void write_index(const std::filesystem::path& path, const IndexImage& index, const FileOps& ops) {
  const SavedGraph& graph = *index.graph;
  const auto count = static_cast<std::uint32_t>(index.count);
  const auto level = [&](std::uint32_t id) { return graph.linked(id) ? graph.level(id) : 0; };
  const filter::TagIndex no_tags(0);
  const filter::TagIndex& tags = index.tags != nullptr ? *index.tags : no_tags;
  std::uint64_t level_sum = 0;
  for (std::uint32_t id = 0; id < count; ++id) {
    level_sum += level(id);
  }

  Header header{.version = format_version,
                .file_size = 0,
                .dims = index.params.dims,
                .m = index.params.m,
                .ef_construction = index.params.ef_construction,
                .capacity = index.params.capacity,
                .seed = index.params.seed,
                .count = count,
                .parent_fallbacks = graph.parent_fallbacks(),
                .entry_point = count == 0 ? no_id : graph.entry_point(),
                .metric = index.params.metric,
                .int8 = !index.codes.empty(),
                .scale = index.scale,
                .offset = index.offset,
                .sections = {}};
  std::optional<Layout> where = layout(header, level_sum, tag_bytes(tags));
  assert(where);  // these bytes are in memory, so their number fits
  header.sections = std::move(where->sections);
  header.file_size = where->file_size;

  AtomicFile file(path, ops);
  SectionWriter out(file, header);
  // Unused slots are written as 0; in memory they hold old ids.
  const auto add_list = [&](std::uint32_t id, std::size_t layer) {
    const std::size_t slots = graph.max_degree(layer);
    std::size_t used = 0;
    if (graph.linked(id)) {
      const auto list = graph.neighbors(id, layer);
      used = list.size();
      out.add(static_cast<std::uint32_t>(used));
      for (const std::uint32_t neighbor : list) {
        out.add(neighbor);
      }
    } else {
      out.add(std::uint32_t{0});
    }
    for (std::size_t i = used; i < slots; ++i) {
      out.add(std::uint32_t{0});
    }
  };
  const auto for_each_id = [&](const auto& add) {
    for (std::uint32_t id = 0; id < count; ++id) {
      add(id);
    }
  };

  out.section(SectionId::vectors, [&] { out.add_all(std::as_bytes(index.rows)); });
  if (index.origin && header.section(SectionId::vectors).crc != index.origin->crc) {
    throw FormatError(
        std::format("{}: section '{}': checksum mismatch: the file this index was opened "
                    "from is damaged, so the index can't be saved",
                    index.origin->name, to_string(SectionId::vectors)));
  }
  if (header.int8) {
    out.section(SectionId::codes, [&] { out.add_all(std::as_bytes(index.codes)); });
  }
  out.section(SectionId::layer0, [&] { for_each_id([&](std::uint32_t id) { add_list(id, 0); }); });
  out.section(SectionId::upper, [&] {
    for_each_id([&](std::uint32_t id) {
      for (std::size_t layer = 1; layer <= level(id); ++layer) {
        add_list(id, layer);
      }
    });
  });
  out.section(SectionId::levels, [&] {
    for_each_id([&](std::uint32_t id) { out.add(static_cast<std::uint8_t>(level(id))); });
  });
  out.section(SectionId::parents, [&] {
    for_each_id([&](std::uint32_t id) { out.add(graph.linked(id) ? graph.parent(id) : no_id); });
  });
  out.section(SectionId::labels, [&] {
    for_each_id([&](std::uint32_t id) { out.add(graph.linked(id) ? index.labels[id] : no_label); });
  });
  out.section(SectionId::tombstones, [&] {
    for (std::size_t w = 0; w * 64 < count; ++w) {
      out.add(w < index.tombstones.size() ? index.tombstones[w] : std::uint64_t{0});
    }
  });
  out.section(SectionId::tags, [&] {
    const auto add_string = [&](const std::string& s) {
      out.add(std::uint64_t{s.size()});
      out.add_all(std::as_bytes(std::span(s)));
    };
    out.add(std::uint64_t{tags.size()});
    tags.for_each([&](const std::string& key, const TagValue& value, const filter::IdSet& ids) {
      add_string(key);
      out.add(static_cast<std::uint8_t>(value.index()));
      if (const auto* text = std::get_if<std::string>(&value)) {
        add_string(*text);
      } else {
        out.add(std::get<std::uint64_t>(value));
      }
      out.add(std::uint64_t{ids.size()});
      for (const std::uint32_t id : ids.sorted()) {
        out.add(id);
      }
    });
  });

  file.write_start(encode_header(header));
  file.commit();
}

IndexFile::IndexFile(const std::filesystem::path& path, RowCheck row_check)
    : name_(path.string()),
      row_check_(row_check),
      file_(map_file(path)),
      header_(decode_header(bytes(), name_)),
      tags_(header_.capacity) {
  layer0_ = section(SectionId::layer0);
  upper_ = section(SectionId::upper);
  levels_ = section(SectionId::levels);
  parents_ = section(SectionId::parents);
  labels_ = section(SectionId::labels);
  if (header_.version >= 2) {
    tombstones_ = section(SectionId::tombstones);
  }
  check_sums();
  read_levels();
  check_tree();
  check_links();
  check_rows();
  check_tombstones();
  if (header_.version >= 2) {
    read_tags();
  }
}

void IndexFile::fail(SectionId id, const std::string& problem) const {
  throw FormatError(std::format("{}: section '{}': {}", name_, to_string(id), problem));
}

std::span<const std::byte> IndexFile::bytes() const noexcept {
  // SAFETY: file_ owns a mapping of exactly this many bytes (null and 0 for an empty file). Valid
  // while *this owns it.
  return {file_.get(), file_.get_deleter().bytes};
}

std::span<const std::byte> IndexFile::section(SectionId id) const {
  const Section& s = header_.section(id);  // decode_header checked that it lies inside the file
  return bytes().subspan(s.offset, s.length);
}

std::span<const std::byte> IndexFile::block(std::uint32_t id, std::size_t layer) const {
  if (layer == 0) {
    const std::size_t size = (1 + (2 * header_.m)) * word;
    return layer0_.subspan(id * size, size);
  }
  const std::size_t size = (1 + header_.m) * word;
  return upper_.subspan((upper_start_[id] + layer - 1) * size, size);
}

std::span<const float> IndexFile::rows() const {
  const auto raw = section(SectionId::vectors);
  // SAFETY: the section starts at a multiple of 64 bytes in a page-aligned mapping, and its length
  // is count padded rows of floats, written as little-endian IEEE floats.
  return {reinterpret_cast<const float*>(raw.data()), raw.size() / sizeof(float)};
}

std::span<const std::int8_t> IndexFile::codes() const {
  const auto raw = section(SectionId::codes);
  // SAFETY: int8_t is a character type, so it may read any bytes.
  return {reinterpret_cast<const std::int8_t*>(raw.data()), raw.size()};
}

std::uint64_t IndexFile::label(std::uint32_t id) const {
  return get<std::uint64_t>(labels_, id * sizeof(std::uint64_t));
}

bool IndexFile::removed(std::uint32_t id) const {
  return !tombstones_.empty() &&
         (get<std::uint64_t>(tombstones_, id / 64 * sizeof(std::uint64_t)) >> (id % 64) & 1U) != 0;
}

std::size_t IndexFile::level(std::uint32_t id) const { return get<std::uint8_t>(levels_, id); }

std::uint32_t IndexFile::parent(std::uint32_t id) const {
  return get<std::uint32_t>(parents_, id * word);
}

void IndexFile::neighbors(std::uint32_t id, std::size_t layer,
                          std::vector<std::uint32_t>& out) const {
  const auto b = block(id, layer);
  out.resize(get<std::uint32_t>(b, 0));
  for (std::size_t i = 0; i < out.size(); ++i) {
    out[i] = get<std::uint32_t>(b, (1 + i) * word);
  }
}

MappedRows IndexFile::take_rows() && {
  return {std::move(file_), header_.section(SectionId::vectors).offset, header_.count,
          header_.dims};
}

void IndexFile::check_sums() const {
  std::size_t end = header_bytes;
  for (const Section& s : header_.sections) {
    const auto gap = bytes().subspan(end, s.offset - end);
    if (!all_zero(gap)) {
      fail(s.id, "the padding before it is not zero");
    }
    // The rows are most of the file: reading them here is what RowCheck::skip avoids.
    const bool skip = s.id == SectionId::vectors && row_check_ == RowCheck::skip;
    if (!skip && crc32c(section(s.id)) != s.crc) {
      fail(s.id, "checksum mismatch: the file is damaged");
    }
    end = s.offset + s.length;
  }
}

void IndexFile::read_levels() {
  const std::size_t blocks = upper_.size() / ((1 + header_.m) * word);
  std::size_t used = 0;
  std::size_t top = 0;
  upper_start_.reserve(count());
  for (std::uint32_t id = 0; id < count(); ++id) {
    if (!linked(id) && level(id) != 0) {
      fail(SectionId::levels, std::format("unused id {} has level {}", id, level(id)));
    }
    upper_start_.push_back(used);
    used += level(id);
    top = std::max(top, level(id));
  }
  if (used != blocks) {
    fail(SectionId::levels,
         std::format("they need {} upper-layer blocks, the file has {}", used, blocks));
  }
  if (count() != 0 && (!linked(entry_point()) || level(entry_point()) != top)) {
    fail(SectionId::levels,
         std::format("the entry point {} is not a node on the top level {}", entry_point(), top));
  }
}

// ADR 0012: the parents form one tree over all linked nodes, and no node is over the child cap.
void IndexFile::check_tree() const {
  std::vector<std::uint32_t> children(count(), 0);
  std::uint32_t root = no_id;
  for (std::uint32_t id = 0; id < count(); ++id) {
    const std::uint32_t p = parent(id);
    if (!linked(id)) {
      if (p != no_id) {
        fail(SectionId::parents, std::format("unused id {} has parent {}", id, p));
      }
    } else if (p == no_id) {
      if (root != no_id) {
        fail(SectionId::parents, std::format("both {} and {} have no parent", root, id));
      }
      root = id;
    } else if (p >= count() || !linked(p)) {
      fail(SectionId::parents, std::format("node {} has parent {}, which is not a node", id, p));
    } else if (++children[p] > header_.m) {
      fail(SectionId::parents, std::format("node {} has more than {} children", p, header_.m));
    }
  }
  // One node without a parent, so a walk up either ends there or never ends. Each walk stops at a
  // node an earlier walk has seen; meeting one of its own is a cycle.
  std::vector<std::uint32_t> walk(count(), no_id);  // the walk that first saw each node
  for (std::uint32_t id = 0; id < count(); ++id) {
    std::uint32_t x = linked(id) ? id : no_id;
    while (x != no_id && walk[x] == no_id) {
      walk[x] = id;
      x = parent(x);
    }
    if (x != no_id && walk[x] == id) {
      fail(SectionId::parents, std::format("node {} is its own ancestor", x));
    }
  }
}

void IndexFile::check_links() const {
  graph::GenerationVisited seen(count());  // the ids of one list
  for (std::uint32_t id = 0; id < count(); ++id) {
    for (std::size_t layer = 0; layer <= level(id); ++layer) {
      const SectionId where = layer == 0 ? SectionId::layer0 : SectionId::upper;
      const auto bad = [&](const std::string& problem) {
        fail(where, std::format("node {} layer {}: {}", id, layer, problem));
      };
      const auto b = block(id, layer);
      const std::size_t slots = (b.size() / word) - 1;
      const std::size_t used = get<std::uint32_t>(b, 0);
      if (used > (linked(id) ? slots : 0)) {
        bad(std::format("{} links, at most {}", used, linked(id) ? slots : 0));
      }
      if (!all_zero(b.subspan((1 + used) * word))) {
        bad("an unused slot is not zero");
      }
      seen.reset();
      for (std::size_t i = 1; i <= used; ++i) {
        const auto n = get<std::uint32_t>(b, i * word);
        if (n >= count() || !linked(n) || n == id || level(n) < layer) {
          bad(std::format("links to {}, which is not another node on this layer", n));
        }
        // A repeated tree neighbour could make pruning write past the end of a list.
        if (!seen.insert(n)) {
          bad(std::format("links to {} twice", n));
        }
      }
    }
  }
  // ADR 0012: both directions of every tree edge. Its own pass, now that every list is in bounds.
  const auto links = [&](std::uint32_t from, std::uint32_t to) {
    const auto b = block(from, 0);
    const std::size_t used = get<std::uint32_t>(b, 0);
    std::size_t i = 1;
    while (i <= used && get<std::uint32_t>(b, i * word) != to) {
      ++i;
    }
    return i <= used;
  };
  for (std::uint32_t id = 0; id < count(); ++id) {
    const std::uint32_t p = parent(id);
    if (p != no_id && (!links(id, p) || !links(p, id))) {
      fail(SectionId::layer0, std::format("node {} and its parent {} don't link both ways", id, p));
    }
  }
}

void IndexFile::check_rows() const {
  const auto all = rows();
  const std::size_t stride = count() == 0 ? 0 : all.size() / count();
  for (std::size_t i = 0; i < count() && row_check_ == RowCheck::full; ++i) {
    try {
      vindex::detail::check_vector(all.subspan(i * stride, header_.dims), header_.dims, "row");
    } catch (const InvalidArgument& e) {
      fail(SectionId::vectors, std::format("id {}: {}", i, e.what()));
    }
  }
  if (!header_.int8) {
    return;
  }
  const auto all_codes = codes();
  if (std::ranges::find(all_codes, std::int8_t{-128}) != all_codes.end()) {
    fail(SectionId::codes, "a code is -128; codes go from -127 to 127");
  }
}

void IndexFile::check_tombstones() const {
  for (std::uint32_t id = 0; id < count(); ++id) {
    if (removed(id) && !linked(id)) {
      fail(SectionId::tombstones, std::format("unused id {} is marked as removed", id));
    }
  }
  if (!tombstones_.empty() && count() % 64 != 0 &&
      get<std::uint64_t>(tombstones_, tombstones_.size() - sizeof(std::uint64_t)) >>
              (count() % 64) !=
          0) {
    fail(SectionId::tombstones, std::format("a bit past the last id {} is set", count() - 1));
  }
}

// Every length is checked against what is left of the section before anything is allocated for it,
// and a bitmap is no larger than the ids it is made of, so memory stays in proportion to the file.
void IndexFile::read_tags() {
  std::span<const std::byte> left = section(SectionId::tags);
  const auto take = [&](std::uint64_t n) {
    if (n > left.size()) {
      fail(SectionId::tags, "it ends in the middle of a tag");
    }
    const auto out = left.first(n);
    left = left.subspan(n);
    return out;
  };
  const auto number = [&] { return get<std::uint64_t>(take(sizeof(std::uint64_t)), 0); };
  const auto text = [&] {
    std::string out;
    const auto raw = take(number());
    out.reserve(raw.size());
    for (const std::byte b : raw) {
      out.push_back(static_cast<char>(b));
    }
    return out;
  };

  std::string last_key;
  TagValue last_value;
  std::vector<std::uint32_t> ids;
  const std::uint64_t count_of_tags = number();
  for (std::uint64_t t = 0; t < count_of_tags; ++t) {
    std::string key = text();
    const auto kind = get<std::uint8_t>(take(1), 0);
    if (kind > 1) {
      fail(SectionId::tags, std::format("tag {} has unknown kind {}", t, kind));
    }
    TagValue value = kind == 0 ? TagValue(number()) : TagValue(text());
    if (t != 0 && std::tie(key, value) <= std::tie(last_key, last_value)) {
      fail(SectionId::tags, std::format("tag {} is repeated or out of order", t));
    }
    const std::uint64_t n = number();
    if (n == 0) {
      fail(SectionId::tags, std::format("tag {} has no vectors", t));
    }
    if (n > left.size() / word) {
      fail(SectionId::tags, "it ends in the middle of a tag");
    }
    const auto raw = take(n * word);
    ids.clear();
    for (std::size_t i = 0; i < n; ++i) {
      const auto id = get<std::uint32_t>(raw, i * word);
      if (id >= count() || !linked(id)) {
        fail(SectionId::tags, std::format("tag {} is on id {}, which is not a node", t, id));
      }
      if (i != 0 && id <= ids.back()) {
        fail(SectionId::tags, std::format("the ids of tag {} are not in order", t));
      }
      ids.push_back(id);
    }
    tags_.add(key, value, ids);
    last_key = std::move(key);
    last_value = std::move(value);
  }
  if (!left.empty()) {
    fail(SectionId::tags, std::format("{} bytes after the last tag", left.size()));
  }
}

}  // namespace vindex::persist
