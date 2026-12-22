// LZNT1 decompression (NTFS file compression). Every chunk header, back
// reference and length is bounds-checked: corrupt or zeroed input fails
// cleanly instead of producing invented data.
#pragma once
#include <cstddef>
#include <cstdint>

namespace arsh {

enum class Lznt1Status { Ok = 0, BadData, OutputLimit };

// Decompresses `in` into `out` (capacity `cap`, normally one compression unit).
// `produced` receives the number of bytes written; the caller zero-fills the
// rest of the unit (NTFS stores trailing zeros implicitly).
Lznt1Status lznt1_decompress(const uint8_t* in, size_t in_len, uint8_t* out, size_t cap, size_t* produced);

const char* lznt1_status_name(Lznt1Status s);

} // namespace arsh
