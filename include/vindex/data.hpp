#pragma once

// Dataset loaders for the TEXMEX .fvecs / .ivecs formats.
//
// Format: each row is a little-endian int32 dimension d followed by d little-endian 4-byte values
// (float32 for .fvecs, int32 for .ivecs). Every row must have the same d.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>

#include "vindex/matrix.hpp"

namespace vindex {

/// Largest dimension a loader accepts. Guards against reading garbage as a huge allocation.
inline constexpr std::size_t max_loader_dims = 65536;

/// Loads a .fvecs file. If expected_dims is set, every row must have exactly that dimension.
/// Throws IoError (missing/unreadable file) or FormatError (empty, truncated, dimension 0 or
/// > max_loader_dims, inconsistent or unexpected dimension).
[[nodiscard]] Matrix<float> load_fvecs(const std::filesystem::path& path,
                                       std::optional<std::size_t> expected_dims = std::nullopt);

/// Loads a .ivecs file (e.g. ground-truth neighbour ids). Same checks as load_fvecs, plus
/// FormatError on any negative value.
[[nodiscard]] Matrix<std::uint32_t> load_ivecs(
    const std::filesystem::path& path, std::optional<std::size_t> expected_dims = std::nullopt);

/// Whether this build can read HDF5 (CMake option VINDEX_HDF5).
[[nodiscard]] bool hdf5_supported() noexcept;

/// Loads a 2-D float dataset (e.g. "train", "test") from an ann-benchmarks HDF5 file.
/// Throws Error if the library was built without HDF5 support.
[[nodiscard]] Matrix<float> load_hdf5_f32(const std::filesystem::path& path,
                                          std::string_view dataset);

}  // namespace vindex
