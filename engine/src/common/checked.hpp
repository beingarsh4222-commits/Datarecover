// ARSH SSD RECOVERY PRO - native engine
// Overflow-checked arithmetic and range validation helpers.
#pragma once
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace arsh {

// Thrown by parsers when on-disk metadata is malformed or out of range.
// Parsers never trust metadata: every offset/length derived from disk goes
// through these helpers before it is used.
class ParseError : public std::runtime_error {
public:
    explicit ParseError(const std::string& what) : std::runtime_error(what) {}
};

template <typename T>
inline bool add_overflows(T a, T b, T* out) {
    static_assert(std::is_unsigned_v<T>, "unsigned only");
    if (a > std::numeric_limits<T>::max() - b) return true;
    *out = static_cast<T>(a + b);
    return false;
}

template <typename T>
inline bool mul_overflows(T a, T b, T* out) {
    static_assert(std::is_unsigned_v<T>, "unsigned only");
    if (a != 0 && b > std::numeric_limits<T>::max() / a) return true;
    *out = static_cast<T>(a * b);
    return false;
}

inline uint64_t checked_add(uint64_t a, uint64_t b, const char* ctx = "add") {
    uint64_t r;
    if (add_overflows(a, b, &r)) throw ParseError(std::string("integer overflow: ") + ctx);
    return r;
}

inline uint64_t checked_mul(uint64_t a, uint64_t b, const char* ctx = "mul") {
    uint64_t r;
    if (mul_overflows(a, b, &r)) throw ParseError(std::string("integer overflow: ") + ctx);
    return r;
}

// True when [offset, offset+length) lies fully inside [0, limit).
inline bool range_within(uint64_t offset, uint64_t length, uint64_t limit) {
    uint64_t end;
    if (add_overflows(offset, length, &end)) return false;
    return end <= limit;
}

inline void require(bool cond, const char* msg) {
    if (!cond) throw ParseError(msg);
}

inline bool is_power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

inline uint64_t div_round_up(uint64_t a, uint64_t b) {
    if (b == 0) throw ParseError("division by zero");
    return a / b + (a % b ? 1 : 0);
}

} // namespace arsh
