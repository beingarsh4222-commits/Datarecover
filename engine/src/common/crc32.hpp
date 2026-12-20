#pragma once
#include <cstddef>
#include <cstdint>

namespace arsh {
// IEEE 802.3 CRC-32 (PNG, ZIP, RAR, 7z). Pass the previous value to continue.
uint32_t crc32(const void* data, size_t len, uint32_t prev = 0);
} // namespace arsh
