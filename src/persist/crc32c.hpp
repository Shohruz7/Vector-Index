#pragma once

// CRC-32C (Castagnoli), the checksum of the index file (ADR 0007).

#include <cstddef>
#include <cstdint>
#include <span>

namespace vindex::persist {

/// The CRC-32C of `bytes`. To checksum data in pieces, pass the previous result as `crc`.
[[nodiscard]] std::uint32_t crc32c(std::span<const std::byte> bytes,
                                   std::uint32_t crc = 0) noexcept;

}  // namespace vindex::persist
