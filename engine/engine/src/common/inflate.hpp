// Raw DEFLATE (RFC 1951) decoder used to verify ZIP / DOCX / XLSX / PPTX
// contents. Self-contained, bounds-checked, with an output limit so that
// corrupted or malicious data ("zip bombs") cannot exhaust memory.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace arsh {

enum class InflateStatus { Ok = 0, BadData, TruncatedInput, OutputLimit };

// Decodes raw DEFLATE data from `in` and appends to `out` (which is cleared).
// Stops with OutputLimit once more than `limit` bytes would be produced.
InflateStatus inflate_raw(const uint8_t* in, size_t in_len, std::vector<uint8_t>& out, size_t limit,
                          size_t* consumed = nullptr);

const char* inflate_status_name(InflateStatus s);

} // namespace arsh
