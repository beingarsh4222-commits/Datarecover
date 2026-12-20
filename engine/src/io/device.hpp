// Read-only block device abstraction.
//
// SAFETY: this interface deliberately has NO write method. Source disks and
// disk images are only ever opened through implementations of this class, so
// the engine cannot write to a source even by mistake.
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace arsh {

enum class IoStatus {
    Ok = 0,
    ReadError = 1,   // media error (bad sector, CRC error) - device still present
    DeviceGone = 2,  // device removed / disconnected
    OutOfRange = 3,  // request beyond device end
    Other = 4,
};

struct IoResult {
    IoStatus status = IoStatus::Ok;
    size_t bytes = 0;
    int os_error = 0;
};

class IoError : public std::runtime_error {
public:
    IoError(IoStatus st, uint64_t off, int os_err, const std::string& msg)
        : std::runtime_error(msg), status(st), offset(off), os_error(os_err) {}
    IoStatus status;
    uint64_t offset;
    int os_error;
};

class BlockDevice {
public:
    virtual ~BlockDevice() = default;
    virtual uint64_t size() const = 0;
    virtual uint32_t logical_sector_size() const = 0;
    virtual uint32_t physical_sector_size() const { return logical_sector_size(); }
    // Reads up to len bytes at an arbitrary byte offset. Implementations take
    // care of any alignment the OS requires. A short read only happens at the
    // device end.
    virtual IoResult read_at(uint64_t offset, void* buf, size_t len) = 0;
    virtual std::string path() const { return {}; }
    virtual bool is_physical_disk() const { return false; }
    // Windows physical disk number (\\.\PhysicalDriveN) or -1.
    virtual int64_t physical_disk_number() const { return -1; }
};

// Reads exactly len bytes or throws IoError.
void read_exact(BlockDevice& dev, uint64_t offset, void* buf, size_t len);
std::vector<uint8_t> read_bytes(BlockDevice& dev, uint64_t offset, size_t len);

// Opens a disk image file, a raw device (\\.\PhysicalDriveN on Windows,
// /dev/sdX elsewhere) or a volume strictly read-only. Throws IoError.
std::unique_ptr<BlockDevice> open_read_only(const std::string& utf8_path);

// A window onto another device (e.g. one partition).
class SubDevice : public BlockDevice {
public:
    SubDevice(std::shared_ptr<BlockDevice> parent, uint64_t offset, uint64_t length);
    uint64_t size() const override { return length_; }
    uint32_t logical_sector_size() const override { return parent_->logical_sector_size(); }
    uint32_t physical_sector_size() const override { return parent_->physical_sector_size(); }
    IoResult read_at(uint64_t offset, void* buf, size_t len) override;
    std::string path() const override { return parent_->path(); }
    bool is_physical_disk() const override { return parent_->is_physical_disk(); }
    int64_t physical_disk_number() const override { return parent_->physical_disk_number(); }
    uint64_t base_offset() const { return offset_; }

private:
    std::shared_ptr<BlockDevice> parent_;
    uint64_t offset_, length_;
};

// In-memory device, used by tests and for previews.
class MemoryDevice : public BlockDevice {
public:
    explicit MemoryDevice(std::vector<uint8_t> data, uint32_t sector = 512) : data_(std::move(data)), sector_(sector) {}
    uint64_t size() const override { return data_.size(); }
    uint32_t logical_sector_size() const override { return sector_; }
    IoResult read_at(uint64_t offset, void* buf, size_t len) override;
    std::vector<uint8_t>& data() { return data_; }

private:
    std::vector<uint8_t> data_;
    uint32_t sector_;
};

} // namespace arsh
