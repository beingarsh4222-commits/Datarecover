// Bounds-checked little/big-endian readers over a byte buffer.
#pragma once
#include "checked.hpp"
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace arsh {

class ByteView {
public:
    ByteView() = default;
    ByteView(const uint8_t* p, size_t n) : p_(p), n_(n) {}
    explicit ByteView(const std::vector<uint8_t>& v) : p_(v.data()), n_(v.size()) {}

    size_t size() const { return n_; }
    const uint8_t* data() const { return p_; }

    bool has(size_t off, size_t len) const { return range_within(off, len, n_); }

    uint8_t u8(size_t off) const { check(off, 1); return p_[off]; }
    uint16_t u16le(size_t off) const { check(off, 2); return uint16_t(p_[off] | (p_[off + 1] << 8)); }
    uint32_t u32le(size_t off) const {
        check(off, 4);
        return uint32_t(p_[off]) | (uint32_t(p_[off + 1]) << 8) | (uint32_t(p_[off + 2]) << 16) | (uint32_t(p_[off + 3]) << 24);
    }
    uint64_t u64le(size_t off) const { return uint64_t(u32le(off)) | (uint64_t(u32le(off + 4)) << 32); }
    uint16_t u16be(size_t off) const { check(off, 2); return uint16_t((p_[off] << 8) | p_[off + 1]); }
    uint32_t u32be(size_t off) const {
        check(off, 4);
        return (uint32_t(p_[off]) << 24) | (uint32_t(p_[off + 1]) << 16) | (uint32_t(p_[off + 2]) << 8) | uint32_t(p_[off + 3]);
    }
    uint64_t u64be(size_t off) const { return (uint64_t(u32be(off)) << 32) | u32be(off + 4); }

    // Little-endian unsigned integer of 1..8 bytes.
    uint64_t uleN(size_t off, size_t n) const {
        check(off, n);
        require(n >= 1 && n <= 8, "uleN width");
        uint64_t v = 0;
        for (size_t i = 0; i < n; ++i) v |= uint64_t(p_[off + i]) << (8 * i);
        return v;
    }
    // Little-endian signed integer of 1..8 bytes (sign-extended).
    int64_t sleN(size_t off, size_t n) const {
        uint64_t v = uleN(off, n);
        if (n < 8 && (v & (uint64_t(1) << (8 * n - 1)))) v |= ~uint64_t(0) << (8 * n);
        return static_cast<int64_t>(v);
    }

    bool equals(size_t off, const void* s, size_t len) const {
        return has(off, len) && std::memcmp(p_ + off, s, len) == 0;
    }
    ByteView sub(size_t off, size_t len) const { check(off, len); return ByteView(p_ + off, len); }

private:
    void check(size_t off, size_t len) const {
        if (!range_within(off, len, n_)) throw ParseError("read out of bounds");
    }
    const uint8_t* p_ = nullptr;
    size_t n_ = 0;
};

// UTF-16LE (possibly unpaired surrogates) to UTF-8. Invalid units become U+FFFD.
inline std::string utf16le_to_utf8(const uint8_t* p, size_t units) {
    std::string out;
    out.reserve(units);
    auto put = [&](uint32_t cp) {
        if (cp < 0x80) out.push_back(char(cp));
        else if (cp < 0x800) { out.push_back(char(0xC0 | (cp >> 6))); out.push_back(char(0x80 | (cp & 0x3F))); }
        else if (cp < 0x10000) {
            out.push_back(char(0xE0 | (cp >> 12))); out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(char(0xF0 | (cp >> 18))); out.push_back(char(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(char(0x80 | ((cp >> 6) & 0x3F))); out.push_back(char(0x80 | (cp & 0x3F)));
        }
    };
    for (size_t i = 0; i < units; ++i) {
        uint32_t u = uint32_t(p[2 * i]) | (uint32_t(p[2 * i + 1]) << 8);
        if (u >= 0xD800 && u <= 0xDBFF && i + 1 < units) {
            uint32_t l = uint32_t(p[2 * i + 2]) | (uint32_t(p[2 * i + 3]) << 8);
            if (l >= 0xDC00 && l <= 0xDFFF) { put(0x10000 + ((u - 0xD800) << 10) + (l - 0xDC00)); ++i; continue; }
            put(0xFFFD);
        } else if (u >= 0xD800 && u <= 0xDFFF) {
            put(0xFFFD);
        } else {
            put(u);
        }
    }
    return out;
}

// Replace characters that are not allowed in Windows file names.
inline std::string sanitize_file_name(const std::string& in) {
    std::string out;
    for (unsigned char c : in) {
        if (c < 0x20 || c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' || c == '|' || c == '?' || c == '*')
            out.push_back('_');
        else
            out.push_back(char(c));
    }
    while (!out.empty() && (out.back() == '.' || out.back() == ' ')) out.pop_back();
    if (out.empty()) out = "_";
    if (out.size() > 200) out.resize(200);
    return out;
}

} // namespace arsh
