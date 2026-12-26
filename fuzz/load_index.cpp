// libFuzzer target for Index::load (ADR 0007). Checksums are recomputed first, because almost no
// changed input would get past them. A file that loads must then be safe to search and to extend:
// asserts and sanitizers are the oracle.
//
// Seeds: tests/data/*.vidx. To run it, see .github/workflows/nightly.yml. In normal builds,
// fuzz/replay_main.cpp runs the seeds through this function as a test.
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <span>
#include <string>
#include <vector>

#include "persist/format.hpp"
#include "restamp.hpp"
#include "vindex/error.hpp"
#include "vindex/filter.hpp"
#include "vindex/index.hpp"

namespace {

using vindex::Index;
using vindex::persist::get;
using vindex::persist::header_bytes;

/// A file may ask for any capacity, which is no bug but would end the fuzzer: out of memory.
bool asks_for_too_much_memory(std::span<const std::byte> file) {
  constexpr double limit = 64.0 * 1024 * 1024;
  const auto field = [&](std::size_t at) {
    return static_cast<double>(get<std::uint64_t>(file, at));
  };
  const double dims = field(16);
  const double m = field(24);
  const double capacity = field(40);
  return capacity * (((dims + 16) * sizeof(float)) + ((2 * m + 1) * sizeof(std::uint32_t)) + 100) >
         limit;
}

void search(const Index& index) {
  const std::vector<float> v(index.dims(), 1.0F);
  constexpr std::size_t k = 3;
  for (const std::size_t ef : {std::size_t{1}, std::size_t{1000}}) {
    (void)index.search(v, k, ef, index.quantized() ? 2 * k : 0);
    // The seeds' tags (tests/save_robustness_test.cpp).
    (void)index.search_filtered(v, k, ef, {{"third", {std::uint64_t{1}, "seven"}}});
  }
}

void use(Index& index) {
  std::vector<float> v(index.dims(), 1.0F);
  constexpr std::size_t k = 3;
  (void)index.search(v, k, 10, index.quantized() ? 2 * k : 0);
  if (index.quantized()) {
    return;
  }
  for (std::uint64_t label = 0; label < 20 && index.size() < index.capacity(); ++label) {
    v[label % v.size()] += static_cast<float>(label);
    try {
      index.add(v, label, std::vector<vindex::Tag>{{.key = "third", .value = label % 3}});
    } catch (const vindex::InvalidArgument&) {  // label in use, or unused ids fill the capacity
      continue;
    }
  }
  // Every node an insert may have linked to, removed or not, must survive the rest.
  for (std::uint64_t label = 0; label < 20; label += 2) {
    (void)index.remove(label);
  }
  (void)index.search(v, k, 1000);
  const Index compact = index.compacted();
  (void)compact.search(v, k, 1000);
  (void)compact.search_filtered(v, k, 1, {{"third", {std::uint64_t{1}}}});
}

}  // namespace

// libFuzzer looks these functions up by name.
// NOLINTBEGIN(readability-identifier-naming)
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const auto input = std::as_bytes(std::span(data, size));
  std::vector<std::byte> file(input.begin(), input.end());
  vindex::test::restamp(file);
  if (file.size() >= header_bytes && asks_for_too_much_memory(file)) {
    return 0;
  }
  static const std::filesystem::path path =
      std::filesystem::temp_directory_path() / std::format("vindex-fuzz-{}.vidx", ::getpid());
  std::string text;
  text.reserve(file.size());
  for (const std::byte b : file) {
    text.push_back(static_cast<char>(b));
  }
  std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
  // FormatError is the expected answer to a bad file.
  bool opened = false;
  try {
    const Index mapped = Index::open_mmap(path);
    opened = true;
    search(mapped);
  } catch (const vindex::FormatError&) {
    opened = false;
  }
  try {
    Index index = Index::load(path);
    if (!opened) {
      std::abort();  // load() checks everything open_mmap() does, and more
    }
    use(index);
  } catch (const vindex::FormatError&) {
    return 0;
  }
  return 0;
}

#ifdef VINDEX_LIBFUZZER
extern "C" std::size_t LLVMFuzzerMutate(std::uint8_t* data, std::size_t size, std::size_t max_size);

// Most of a small file is the header's zero padding, where any change is rejected at once. Three
// times out of four, change only the sections, and keep the size, which the header fixes.
extern "C" std::size_t LLVMFuzzerCustomMutator(std::uint8_t* data, std::size_t size,
                                               std::size_t max_size, unsigned int seed) {
  if (size <= header_bytes || seed % 4 == 0) {
    return LLVMFuzzerMutate(data, size, max_size);
  }
  const std::size_t body = size - header_bytes;
  (void)LLVMFuzzerMutate(std::span(data, size).subspan(header_bytes).data(), body, body);
  return size;
}
#endif
// NOLINTEND(readability-identifier-naming)
