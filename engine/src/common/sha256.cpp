#include "sha256.hpp"
#include <cstring>

namespace arsh {

static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
    0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
    0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

static inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

void Sha256::reset() {
    static const uint32_t init[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                     0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::memcpy(s_.h, init, sizeof(init));
    s_.total_len = 0;
    s_.buf_len = 0;
    std::memset(s_.buf, 0, sizeof(s_.buf));
}

void Sha256::block(const uint8_t* p) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i)
        w[i] = (uint32_t(p[4 * i]) << 24) | (uint32_t(p[4 * i + 1]) << 16) | (uint32_t(p[4 * i + 2]) << 8) | p[4 * i + 3];
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = s_.h[0], b = s_.h[1], c = s_.h[2], d = s_.h[3], e = s_.h[4], f = s_.h[5], g = s_.h[6], h = s_.h[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + S1 + ch + K[i] + w[i];
        uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + mj;
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s_.h[0] += a; s_.h[1] += b; s_.h[2] += c; s_.h[3] += d;
    s_.h[4] += e; s_.h[5] += f; s_.h[6] += g; s_.h[7] += h;
}

void Sha256::update(const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    s_.total_len += len;
    if (s_.buf_len) {
        size_t take = 64 - s_.buf_len;
        if (take > len) take = len;
        std::memcpy(s_.buf + s_.buf_len, p, take);
        s_.buf_len += uint32_t(take);
        p += take; len -= take;
        if (s_.buf_len == 64) { block(s_.buf); s_.buf_len = 0; }
    }
    while (len >= 64) { block(p); p += 64; len -= 64; }
    if (len) { std::memcpy(s_.buf, p, len); s_.buf_len = uint32_t(len); }
}

std::array<uint8_t, 32> Sha256::finish() {
    uint64_t bits = s_.total_len * 8;
    uint8_t pad = 0x80;
    uint64_t saved = s_.total_len;
    update(&pad, 1);
    uint8_t zero = 0;
    while (s_.buf_len != 56) update(&zero, 1);
    uint8_t lenb[8];
    for (int i = 0; i < 8; ++i) lenb[i] = uint8_t(bits >> (56 - 8 * i));
    update(lenb, 8);
    std::array<uint8_t, 32> out{};
    for (int i = 0; i < 8; ++i) {
        out[4 * i] = uint8_t(s_.h[i] >> 24); out[4 * i + 1] = uint8_t(s_.h[i] >> 16);
        out[4 * i + 2] = uint8_t(s_.h[i] >> 8); out[4 * i + 3] = uint8_t(s_.h[i]);
    }
    (void)saved;
    reset();
    return out;
}

std::string Sha256::to_hex(const uint8_t* p, size_t n) {
    static const char* hx = "0123456789abcdef";
    std::string s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) { s.push_back(hx[p[i] >> 4]); s.push_back(hx[p[i] & 15]); }
    return s;
}

std::string Sha256::finish_hex() { auto d = finish(); return to_hex(d.data(), d.size()); }

std::string Sha256::hash_hex(const void* data, size_t len) {
    Sha256 s; s.update(data, len); return s.finish_hex();
}

} // namespace arsh
