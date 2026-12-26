#pragma once

// The versions of crc32c() and which of them this CPU can run (ADR 0007, amendment 2).
//
// crc32c_x86.cpp and crc32c_arm.cpp are compiled for more than the baseline CPU. They include this
// header, so the rule in distance/kernels.hpp holds here too: no inline or template functions.

#include <cstddef>
#include <cstdint>

namespace vindex::persist {

/// Continues a CRC over n bytes, without the bit flips before the first and after the last byte.
/// Reads exactly n bytes; no alignment requirement.
using Crc32cFn = std::uint32_t (*)(const std::byte* bytes, std::size_t n,
                                   std::uint32_t crc) noexcept;

/// Works on every CPU.
std::uint32_t crc32c_tables(const std::byte* bytes, std::size_t n, std::uint32_t crc) noexcept;
#ifdef __x86_64__
/// Needs SSE4.2.
std::uint32_t crc32c_x86(const std::byte* bytes, std::size_t n, std::uint32_t crc) noexcept;
#elif defined(__aarch64__)
/// Needs the CRC32 extension, which is optional in ARMv8.0.
std::uint32_t crc32c_arm(const std::byte* bytes, std::size_t n, std::uint32_t crc) noexcept;
#endif

/// The version that uses this CPU's CRC-32C instructions; nullptr if it has none.
[[nodiscard]] Crc32cFn crc32c_hardware() noexcept;

/// The version crc32c() uses, chosen once: the CPU's instructions, or the tables if it has none or
/// VINDEX_FORCE_SCALAR is set.
[[nodiscard]] Crc32cFn crc32c_active() noexcept;

}  // namespace vindex::persist
