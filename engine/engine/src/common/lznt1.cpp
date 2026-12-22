// LZNT1: a stream of chunks, each holding up to 4096 uncompressed bytes.
// Chunk header (16 bits): bit 15 = compressed, bits 12-14 = signature (3),
// bits 0-11 = chunk data size - 1. A compressed chunk is a sequence of flag
// bytes, each followed by 8 items: a literal byte (flag bit 0) or a 16-bit
// back reference (flag bit 1) whose offset/length split depends on how many
// bytes of the current chunk have been produced so far.
#include "lznt1.hpp"
#include <algorithm>
#include <cstring>

namespace arsh {

namespace {
constexpr size_t kChunk = 4096;
}

Lznt1Status lznt1_decompress(const uint8_t* in, size_t in_len, uint8_t* out, size_t cap, size_t* produced) {
    size_t ip = 0, op = 0;
    if (produced) *produced = 0;
    while (ip + 2 <= in_len) {
        uint16_t h = uint16_t(in[ip] | (in[ip + 1] << 8));
        if (h == 0) {
            // End marker. Only zero padding may follow it; anything else means
            // a damaged chunk header (e.g. a zeroed / TRIM-erased cluster).
            for (size_t k = ip + 2; k < in_len; ++k)
                if (in[k] != 0) return Lznt1Status::BadData;
            break;
        }
        size_t data_len = size_t(h & 0x0FFF) + 1;
        bool compressed = (h & 0x8000) != 0;
        if (((h >> 12) & 7) != 3) return Lznt1Status::BadData;
        ip += 2;
        if (data_len > in_len - ip) return Lznt1Status::BadData;
        const size_t chunk_start = op;
        if (cap - op < (compressed ? 1 : data_len)) return Lznt1Status::OutputLimit;
        const size_t chunk_cap = std::min(kChunk, cap - op);
        const size_t end = ip + data_len;
        if (!compressed) {
            if (data_len > chunk_cap) return Lznt1Status::BadData;
            std::memcpy(out + op, in + ip, data_len);
            op += data_len;
            ip = end;
        } else {
            while (ip < end) {
                uint8_t flags = in[ip++];
                for (int bit = 0; bit < 8 && ip < end; ++bit, flags >>= 1) {
                    if (!(flags & 1)) {
                        if (op - chunk_start >= chunk_cap) return Lznt1Status::BadData;
                        out[op++] = in[ip++];
                        continue;
                    }
                    if (ip + 2 > end) return Lznt1Status::BadData;
                    uint16_t tok = uint16_t(in[ip] | (in[ip + 1] << 8));
                    ip += 2;
                    size_t pos = op - chunk_start;
                    if (pos == 0) return Lznt1Status::BadData; // nothing to refer back to
                    unsigned lg = 0;
                    for (size_t i = pos - 1; i >= 0x10; i >>= 1) ++lg;
                    size_t back = size_t(tok >> (12 - lg)) + 1;
                    size_t len = size_t(tok & (0x0FFFu >> lg)) + 3;
                    if (back > pos) return Lznt1Status::BadData;
                    if (len > chunk_cap - pos) return Lznt1Status::BadData;
                    for (size_t k = 0; k < len; ++k, ++op) out[op] = out[op - back]; // overlapping copy is intended
                }
            }
            // A compressed chunk shorter than 4096 bytes is followed by zeros
            // up to the chunk boundary when another chunk follows.
            size_t got = op - chunk_start;
            if (got < chunk_cap && ip + 2 <= in_len && (in[ip] | (in[ip + 1] << 8)) != 0) {
                std::memset(out + op, 0, chunk_cap - got);
                op = chunk_start + chunk_cap;
            }
        }
        if (op >= cap) break;
    }
    if (produced) *produced = op;
    return Lznt1Status::Ok;
}

const char* lznt1_status_name(Lznt1Status s) {
    switch (s) {
    case Lznt1Status::Ok: return "ok";
    case Lznt1Status::BadData: return "invalid LZNT1 data";
    case Lznt1Status::OutputLimit: return "LZNT1 output exceeds compression unit";
    }
    return "unknown";
}

} // namespace arsh
