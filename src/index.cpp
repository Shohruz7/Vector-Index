// The public Index: a pimpl over detail::IndexCore<DefaultGraph> (src/index_core.hpp), which holds
// all of the logic so the M4 ablation variants can share it.
#include "vindex/index.hpp"

#include <cstdint>
#include <filesystem>
#include <format>
#include <memory>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include "index_core.hpp"
#include "index_internal.hpp"
#include "persist/index_file.hpp"
#include "vindex/error.hpp"
#include "vindex/filter.hpp"

namespace vindex {

struct Index::Impl : detail::IndexCore<DefaultGraph> {
  using IndexCore::IndexCore;
};

Index::Index(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
Index::Index(const IndexParams& params) : impl_(std::make_unique<Impl>(params)) {}

Index::~Index() = default;
Index::Index(Index&&) noexcept = default;
Index& Index::operator=(Index&&) noexcept = default;

void Index::add(std::span<const float> vector, std::uint64_t label) { impl_->add(vector, label); }

void Index::add(std::span<const float> vector, std::uint64_t label, std::span<const Tag> tags) {
  impl_->add(vector, label, tags);
}

void Index::add_batch(const Matrix<float>& vectors, std::size_t threads) {
  impl_->add_batch(vectors, threads);
}

void Index::add_batch(const Matrix<float>& vectors, std::span<const std::vector<Tag>> tags,
                      std::size_t threads) {
  if (tags.size() != vectors.rows()) {
    throw InvalidArgument(std::format("Index::add_batch: {} lists of tags for {} vectors",
                                      tags.size(), vectors.rows()));
  }
  impl_->add_batch(vectors, tags, threads);
}

std::vector<Neighbor> Index::search(std::span<const float> query, std::size_t k,
                                    std::size_t ef) const {
  return impl_->search(query, k, ef);
}

bool Index::remove(std::uint64_t label) { return impl_->remove(label); }

Index Index::compacted(std::size_t threads) const {
  auto fresh = std::make_unique<Impl>(impl_->params());
  impl_->copy_live_to(*fresh, threads);
  return Index(std::move(fresh));
}

SearchWithStats Index::search_with_stats(std::span<const float> query, std::size_t k,
                                         std::size_t ef) const {
  return impl_->search_with_stats(query, k, ef);
}

std::vector<Neighbor> Index::search_filtered(std::span<const float> query, std::size_t k,
                                             std::size_t ef, const Filter& filter,
                                             std::size_t rerank_k) const {
  return impl_->search_filtered(query, k, ef, filter, rerank_k);
}

SearchWithStats Index::search_filtered_with_stats(std::span<const float> query, std::size_t k,
                                                  std::size_t ef, const Filter& filter,
                                                  std::size_t rerank_k) const {
  return impl_->search_filtered_with_stats(query, k, ef, filter, rerank_k);
}

SearchResult Index::search(const Matrix<float>& queries, std::size_t k, std::size_t ef) const {
  return impl_->search(queries, k, ef);
}

void Index::quantize(const std::filesystem::path& path) { impl_->quantize(path); }

void Index::save(const std::filesystem::path& path) const { impl_->save(path); }

namespace {

template <class Impl>
std::unique_ptr<Impl> open(const std::filesystem::path& path, persist::RowCheck row_check) {
  try {
    return std::make_unique<Impl>(persist::IndexFile(path, row_check));
  } catch (const std::length_error&) {  // from std::vector: a size no allocator can give
    throw FormatError(std::format("{}: header: the capacity is too large", path.string()));
  }
}

}  // namespace

Index Index::load(const std::filesystem::path& path) {
  return Index(open<Impl>(path, persist::RowCheck::full));
}

Index Index::open_mmap(const std::filesystem::path& path) {
  return Index(open<Impl>(path, persist::RowCheck::skip));
}

bool Index::quantized() const noexcept { return impl_->quantized(); }
IndexMemory Index::memory() const { return impl_->memory(); }

std::vector<Neighbor> Index::search(std::span<const float> query, std::size_t k, std::size_t ef,
                                    std::size_t rerank_k) const {
  return impl_->search(query, k, ef, rerank_k);
}

SearchResult Index::search(const Matrix<float>& queries, std::size_t k, std::size_t ef,
                           std::size_t rerank_k) const {
  return impl_->search(queries, k, ef, rerank_k);
}

SearchWithStats Index::search_with_stats(std::span<const float> query, std::size_t k,
                                         std::size_t ef, std::size_t rerank_k) const {
  return impl_->search_with_stats(query, k, ef, rerank_k);
}

std::size_t Index::size() const noexcept { return impl_->size(); }
std::size_t Index::removed() const noexcept { return impl_->removed(); }
std::size_t Index::capacity() const noexcept { return impl_->params().capacity; }
std::size_t Index::dims() const noexcept { return impl_->params().dims; }
Metric Index::metric() const noexcept { return impl_->params().metric; }
const IndexParams& Index::params() const noexcept { return impl_->params(); }
IndexStats Index::stats() const { return impl_->stats(); }

const DefaultGraph& IndexInternals::graph(const Index& index) { return index.impl_->graph(); }
const Matrix<float>& IndexInternals::vectors(const Index& index) { return index.impl_->vectors(); }
std::uint64_t IndexInternals::label(const Index& index, std::uint32_t id) {
  return index.impl_->label(id);
}

}  // namespace vindex
