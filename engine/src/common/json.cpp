#include "json.hpp"
#include <cctype>

namespace arsh {

namespace {
struct P {
    const std::string& s; size_t i = 0;
    void ws() { while (i < s.size() && std::isspace((unsigned char)s[i])) ++i; }
    bool lit(char c) { ws(); if (i < s.size() && s[i] == c) { ++i; return true; } return false; }
    bool str(std::string& o) {
        ws();
        if (i >= s.size() || s[i] != '"') return false;
        ++i;
        while (i < s.size() && s[i] != '"') {
            char c = s[i++];
            if (c == '\\') {
                if (i >= s.size()) return false;
                char e = s[i++];
                switch (e) {
                case 'n': o += '\n'; break; case 't': o += '\t'; break; case 'r': o += '\r'; break;
                case 'b': o += '\b'; break; case 'f': o += '\f'; break;
                case 'u': {
                    if (i + 4 > s.size()) return false;
                    unsigned v = std::stoul(s.substr(i, 4), nullptr, 16); i += 4;
                    if (v < 0x80) o += char(v);
                    else if (v < 0x800) { o += char(0xC0 | (v >> 6)); o += char(0x80 | (v & 0x3F)); }
                    else { o += char(0xE0 | (v >> 12)); o += char(0x80 | ((v >> 6) & 0x3F)); o += char(0x80 | (v & 0x3F)); }
                    break;
                }
                default: o += e;
                }
            } else o += c;
        }
        if (i >= s.size()) return false;
        ++i;
        return true;
    }
    bool scalar(std::string& o) {
        ws();
        if (i < s.size() && s[i] == '"') return str(o);
        size_t st = i;
        while (i < s.size() && (std::isalnum((unsigned char)s[i]) || s[i] == '-' || s[i] == '+' || s[i] == '.')) ++i;
        if (i == st) return false;
        o = s.substr(st, i - st);
        return true;
    }
};
} // namespace

bool parse_flat_json(const std::string& in, std::map<std::string, std::string>& out) {
    try {
        P p{in};
        if (!p.lit('{')) return false;
        if (p.lit('}')) return true;
        for (;;) {
            std::string k, v;
            if (!p.str(k) || !p.lit(':') || !p.scalar(v)) return false;
            out[k] = v;
            if (p.lit(',')) continue;
            if (p.lit('}')) break;
            return false;
        }
        p.ws();
        return p.i == in.size();
    } catch (...) {
        return false;
    }
}

} // namespace arsh
