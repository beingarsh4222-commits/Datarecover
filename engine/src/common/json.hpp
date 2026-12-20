// Minimal JSON writer used for the C ABI (the managed side parses with
// System.Text.Json). Writer only; options coming from managed code are parsed
// by the tiny reader at the bottom which only supports flat objects.
#pragma once
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace arsh {

class JsonWriter {
public:
    JsonWriter& begin_object() { sep(); s_ += '{'; first_.push_back(true); return *this; }
    JsonWriter& end_object() { s_ += '}'; if (!first_.empty()) first_.pop_back(); return *this; }
    JsonWriter& begin_array() { sep(); s_ += '['; first_.push_back(true); return *this; }
    JsonWriter& end_array() { s_ += ']'; if (!first_.empty()) first_.pop_back(); return *this; }
    JsonWriter& key(const std::string& k) { sep(); str_raw(k); s_ += ':'; after_key_ = true; return *this; }
    JsonWriter& value(const std::string& v) { sep(); str_raw(v); return *this; }
    JsonWriter& value(const char* v) { return value(std::string(v ? v : "")); }
    JsonWriter& value(bool v) { sep(); s_ += v ? "true" : "false"; return *this; }
    JsonWriter& value(int64_t v) { sep(); s_ += std::to_string(v); return *this; }
    JsonWriter& value(uint64_t v) { sep(); s_ += std::to_string(v); return *this; }
    JsonWriter& value(int v) { return value(int64_t(v)); }
    JsonWriter& value(uint32_t v) { return value(uint64_t(v)); }
    JsonWriter& value(double v) { sep(); char b[64]; std::snprintf(b, sizeof b, "%.6g", v); s_ += b; return *this; }
    JsonWriter& null() { sep(); s_ += "null"; return *this; }
    // Inserts an already-serialized JSON value.
    JsonWriter& raw(const std::string& json) { sep(); s_ += json; return *this; }

    template <typename T> JsonWriter& kv(const std::string& k, const T& v) { key(k); return value(v); }

    const std::string& str() const { return s_; }

private:
    void sep() {
        if (after_key_) { after_key_ = false; return; }
        if (!first_.empty()) { if (!first_.back()) s_ += ','; first_.back() = false; }
    }
    void str_raw(const std::string& v) {
        s_ += '"';
        for (unsigned char c : v) {
            switch (c) {
            case '"': s_ += "\\\""; break;
            case '\\': s_ += "\\\\"; break;
            case '\n': s_ += "\\n"; break;
            case '\r': s_ += "\\r"; break;
            case '\t': s_ += "\\t"; break;
            default:
                if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); s_ += b; }
                else s_ += char(c);
            }
        }
        s_ += '"';
    }
    std::string s_;
    std::vector<bool> first_;
    bool after_key_ = false;
};

// Parses a flat JSON object of string/number/bool values: {"a":1,"b":"x"}.
// Anything else is rejected. Values are returned as strings.
bool parse_flat_json(const std::string& in, std::map<std::string, std::string>& out);

} // namespace arsh
