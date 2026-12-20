// Self-contained SHA-256 (FIPS 180-4). The context is plain data so that it
// can be checkpointed to disk for resumable imaging.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace arsh {

class Sha256 {
public:
    struct State {
        uint32_t h[8];
        uint64_t total_len;  // bytes processed
        uint8_t buf[64];
        uint32_t buf_len;
    };

    Sha256() { reset(); }
    void reset();
    void update(const void* data, size_t len);
    std::array<uint8_t, 32> finish();
    std::string finish_hex();

    const State& state() const { return s_; }
    void restore(const State& st) { s_ = st; }

    static std::string to_hex(const uint8_t* p, size_t n);
    static std::string hash_hex(const void* data, size_t len);

private:
    void block(const uint8_t* p);
    State s_{};
};

} // namespace arsh
