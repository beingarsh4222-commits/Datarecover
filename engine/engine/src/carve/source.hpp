// Random-access byte sources used by format validators. A source can be a
// window on a device (carving), a list of filesystem extents (pre-recovery
// verification) or a recovered file on disk (post-recovery verification).
#pragma once
#include "../fs/types.hpp"
#include "../io/device.hpp"
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace arsh {

class Source {
public:
    virtual ~Source() = default;
    virtual uint64_t size() const = 0;
    // Reads exactly len bytes or returns false (read error / out of range).
    virtual bool read(uint64_t off, void* buf, size_t len) = 0;
};

// Caches a window so that byte-by-byte structure walks stay cheap.
class BufferedSource : public Source {
public:
    explicit BufferedSource(Source& inner, size_t window = 1u << 20) : in_(inner), win_(window) {}
    uint64_t size() const override { return in_.size(); }
    bool read(uint64_t off, void* buf, size_t len) override;
    // Returns a pointer to at least `len` contiguous bytes, or nullptr.
    const uint8_t* peek(uint64_t off, size_t len);
    // Finds the first occurrence of `pat` in [from, to). Returns UINT64_MAX if absent.
    uint64_t find(uint64_t from, uint64_t to, const void* pat, size_t plen);
    bool last_error() const { return error_; }

private:
    bool fill(uint64_t off, size_t len);
    Source& in_;
    size_t win_;
    uint64_t base_ = 0;
    std::vector<uint8_t> buf_;
    bool error_ = false;
};

class DeviceSource : public Source {
public:
    DeviceSource(BlockDevice& d, uint64_t base, uint64_t len) : d_(d), base_(base), len_(len) {}
    uint64_t size() const override { return len_; }
    bool read(uint64_t off, void* buf, size_t len) override;

private:
    BlockDevice& d_;
    uint64_t base_, len_;
};

// Concatenation of filesystem extents, truncated to the logical file size.
class ExtentSource : public Source {
public:
    ExtentSource(BlockDevice& d, const FsEntry& e);
    uint64_t size() const override { return size_; }
    bool read(uint64_t off, void* buf, size_t len) override;
    uint64_t unreadable_bytes() const { return unreadable_; }
    bool device_gone() const { return gone_; }
    // When true, unreadable sectors are zero-filled instead of failing.
    void set_tolerant(bool t) { tolerant_ = t; }

    // NTFS LZNT1-compressed streams: the logical (decompressed) data is
    // produced one compression unit at a time.
    bool is_compressed() const { return e_.compression_unit != 0 && !e_.resident; }
    uint64_t unit_count() const;
    // Bytes of real (non-sparse) clusters backing unit k: 0 = sparse (all
    // zeros by definition), == unit size = stored uncompressed, else compressed.
    uint64_t unit_allocated(uint64_t k) const;
    // Units whose compressed data failed to decode (zero-filled when tolerant).
    uint64_t corrupt_units() const { return corrupt_units_; }

private:
    bool read_compressed(uint64_t off, uint8_t* out, size_t len);
    bool decode_unit(uint64_t k);
    // Reads raw (on-disk) bytes at logical raw offset; returns bytes that were unreadable.
    bool read_raw(uint64_t off, uint8_t* out, size_t len, uint64_t* bad);

    BlockDevice& d_;
    const FsEntry& e_;
    uint64_t size_;
    uint64_t unreadable_ = 0;
    bool tolerant_ = false;
    bool gone_ = false;
    std::vector<uint8_t> unit_;
    uint64_t unit_idx_ = UINT64_MAX;
    uint64_t corrupt_units_ = 0;
};

class MemorySource : public Source {
public:
    MemorySource(const uint8_t* p, size_t n) : p_(p), n_(n) {}
    uint64_t size() const override { return n_; }
    bool read(uint64_t off, void* buf, size_t len) override;

private:
    const uint8_t* p_;
    size_t n_;
};

class FileSource : public Source {
public:
    explicit FileSource(const std::string& utf8_path);
    ~FileSource() override;
    bool ok() const { return dev_ != nullptr; }
    uint64_t size() const override;
    bool read(uint64_t off, void* buf, size_t len) override;

private:
    std::unique_ptr<BlockDevice> dev_;
};

} // namespace arsh
