// Canonical-Huffman DEFLATE decoder (structure follows the reference
// algorithm described in RFC 1951). Every table and length is validated.
#include "inflate.hpp"

namespace arsh {

namespace {

struct Fail { InflateStatus status; };

struct Huffman {
    short count[16] = {};
    short symbol[320] = {};
};

struct State {
    const uint8_t* in;
    size_t in_len;
    size_t pos = 0;
    uint32_t bitbuf = 0;
    int bitcnt = 0;
    std::vector<uint8_t>* out;
    size_t limit;
};

int bits(State& s, int need) {
    uint64_t val = s.bitbuf;
    while (s.bitcnt < need) {
        if (s.pos >= s.in_len) throw Fail{InflateStatus::TruncatedInput};
        val |= uint64_t(s.in[s.pos++]) << s.bitcnt;
        s.bitcnt += 8;
    }
    s.bitbuf = uint32_t(val >> need);
    s.bitcnt -= need;
    return int(val & ((uint64_t(1) << need) - 1));
}

void put(State& s, uint8_t b) {
    if (s.out->size() >= s.limit) throw Fail{InflateStatus::OutputLimit};
    s.out->push_back(b);
}

void stored(State& s) {
    s.bitbuf = 0;
    s.bitcnt = 0;
    if (s.pos + 4 > s.in_len) throw Fail{InflateStatus::TruncatedInput};
    unsigned len = s.in[s.pos] | (s.in[s.pos + 1] << 8);
    unsigned nlen = s.in[s.pos + 2] | (s.in[s.pos + 3] << 8);
    s.pos += 4;
    if (len != (~nlen & 0xFFFFu)) throw Fail{InflateStatus::BadData};
    if (s.pos + len > s.in_len) throw Fail{InflateStatus::TruncatedInput};
    if (s.out->size() + len > s.limit) throw Fail{InflateStatus::OutputLimit};
    s.out->insert(s.out->end(), s.in + s.pos, s.in + s.pos + len);
    s.pos += len;
}

int decode(State& s, const Huffman& h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; ++len) {
        code |= bits(s, 1);
        int count = h.count[len];
        if (code - count < first) return h.symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    throw Fail{InflateStatus::BadData};
}

// Returns 0 for a complete code, >0 incomplete, <0 over-subscribed.
int construct(Huffman& h, const short* length, int n) {
    for (int len = 0; len <= 15; ++len) h.count[len] = 0;
    for (int sym = 0; sym < n; ++sym) {
        if (length[sym] < 0 || length[sym] > 15) return -1;
        h.count[length[sym]]++;
    }
    if (h.count[0] == n) return 0;
    int left = 1;
    for (int len = 1; len <= 15; ++len) {
        left <<= 1;
        left -= h.count[len];
        if (left < 0) return left;
    }
    short offs[16];
    offs[1] = 0;
    for (int len = 1; len < 15; ++len) offs[len + 1] = short(offs[len] + h.count[len]);
    for (int sym = 0; sym < n; ++sym)
        if (length[sym] != 0) h.symbol[offs[length[sym]]++] = short(sym);
    return left;
}

void codes(State& s, const Huffman& lencode, const Huffman& distcode, size_t base) {
    static const short lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const short lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const int dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const short dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    for (;;) {
        int symbol = decode(s, lencode);
        if (symbol < 256) { put(s, uint8_t(symbol)); continue; }
        if (symbol == 256) return;
        symbol -= 257;
        if (symbol >= 29) throw Fail{InflateStatus::BadData};
        int len = lbase[symbol] + bits(s, lext[symbol]);
        symbol = decode(s, distcode);
        if (symbol < 0 || symbol >= 30) throw Fail{InflateStatus::BadData};
        size_t dist = size_t(dbase[symbol] + bits(s, dext[symbol]));
        size_t have = s.out->size() - base;
        if (dist > have) throw Fail{InflateStatus::BadData};
        if (s.out->size() + size_t(len) > s.limit) throw Fail{InflateStatus::OutputLimit};
        size_t from = s.out->size() - dist;
        for (int i = 0; i < len; ++i) s.out->push_back((*s.out)[from + size_t(i)]);
    }
}

struct FixedTables {
    Huffman lencode, distcode;
    FixedTables() {
        short lengths[320];
        int sym = 0;
        for (; sym < 144; ++sym) lengths[sym] = 8;
        for (; sym < 256; ++sym) lengths[sym] = 9;
        for (; sym < 280; ++sym) lengths[sym] = 7;
        for (; sym < 288; ++sym) lengths[sym] = 8;
        construct(lencode, lengths, 288);
        for (sym = 0; sym < 30; ++sym) lengths[sym] = 5;
        construct(distcode, lengths, 30);
    }
};

void fixed(State& s, size_t base) {
    static const FixedTables tables; // C++11 magic static: thread-safe initialisation
    codes(s, tables.lencode, tables.distcode, base);
}

void dynamic(State& s, size_t base) {
    static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    short lengths[320] = {};
    int nlen = bits(s, 5) + 257;
    int ndist = bits(s, 5) + 1;
    int ncode = bits(s, 4) + 4;
    if (nlen > 286 || ndist > 30) throw Fail{InflateStatus::BadData};
    int index = 0;
    for (; index < ncode; ++index) lengths[order[index]] = short(bits(s, 3));
    for (; index < 19; ++index) lengths[order[index]] = 0;
    Huffman lencode, distcode;
    if (construct(lencode, lengths, 19) != 0) throw Fail{InflateStatus::BadData};
    index = 0;
    while (index < nlen + ndist) {
        int symbol = decode(s, lencode);
        if (symbol < 0) throw Fail{InflateStatus::BadData};
        if (symbol < 16) { lengths[index++] = short(symbol); continue; }
        short len = 0;
        if (symbol == 16) {
            if (index == 0) throw Fail{InflateStatus::BadData};
            len = lengths[index - 1];
            symbol = 3 + bits(s, 2);
        } else if (symbol == 17) {
            symbol = 3 + bits(s, 3);
        } else {
            symbol = 11 + bits(s, 7);
        }
        if (index + symbol > nlen + ndist) throw Fail{InflateStatus::BadData};
        while (symbol--) lengths[index++] = len;
    }
    if (lengths[256] == 0) throw Fail{InflateStatus::BadData};
    int err = construct(lencode, lengths, nlen);
    if (err < 0 || (err > 0 && nlen - lencode.count[0] != 1)) throw Fail{InflateStatus::BadData};
    err = construct(distcode, lengths + nlen, ndist);
    if (err < 0 || (err > 0 && ndist - distcode.count[0] != 1)) throw Fail{InflateStatus::BadData};
    codes(s, lencode, distcode, base);
}

} // namespace

InflateStatus inflate_raw(const uint8_t* in, size_t in_len, std::vector<uint8_t>& out, size_t limit, size_t* consumed) {
    out.clear();
    State s{in, in_len, 0, 0, 0, &out, limit};
    try {
        int last;
        do {
            last = bits(s, 1);
            int type = bits(s, 2);
            if (type == 0) stored(s);
            else if (type == 1) fixed(s, 0);
            else if (type == 2) dynamic(s, 0);
            else throw Fail{InflateStatus::BadData};
        } while (!last);
    } catch (const Fail& f) {
        if (consumed) *consumed = s.pos;
        return f.status;
    }
    if (consumed) *consumed = s.pos;
    return InflateStatus::Ok;
}

const char* inflate_status_name(InflateStatus st) {
    switch (st) {
    case InflateStatus::Ok: return "ok";
    case InflateStatus::BadData: return "invalid compressed data";
    case InflateStatus::TruncatedInput: return "compressed data ends early";
    case InflateStatus::OutputLimit: return "decompressed size exceeds limit";
    }
    return "?";
}

} // namespace arsh
