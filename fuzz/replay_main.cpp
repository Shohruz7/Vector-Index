// Runs files through the fuzz target without libFuzzer, so that every compiler and platform tests
// the seeds: vindex-fuzz-replay <directory>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <vector>

// NOLINTNEXTLINE(readability-identifier-naming): libFuzzer's name
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

int main(int argc, char** argv) {
  const std::span args(argv, static_cast<std::size_t>(argc));
  std::size_t files = 0;
  try {
    if (args.size() == 2) {
      for (const auto& entry : std::filesystem::directory_iterator(args[1])) {
        std::ifstream in(entry.path(), std::ios::binary);
        const std::vector<char> text{std::istreambuf_iterator<char>(in),
                                     std::istreambuf_iterator<char>()};
        const std::vector<std::uint8_t> bytes(text.begin(), text.end());
        (void)LLVMFuzzerTestOneInput(bytes.data(), bytes.size());
        ++files;
      }
    }
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
  std::cout << files << " files\n";
  return files == 0 ? 1 : 0;
}
