#include "device.hpp"
#include "../common/checked.hpp"
#include "../platform/utf.hpp"
#include <algorithm>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/fs.h>
#include <sys/ioctl.h>
#endif
#endif

namespace arsh {

void read_exact(BlockDevice& dev, uint64_t offset, void* buf, size_t len) {
    if (!range_within(offset, len, dev.size()))
        throw IoError(IoStatus::OutOfRange, offset, 0, "read beyond end of device");
    IoResult r = dev.read_at(offset, buf, len);
    if (r.status != IoStatus::Ok || r.bytes != len)
        throw IoError(r.status == IoStatus::Ok ? IoStatus::Other : r.status, offset, r.os_error, "device read failed");
}

std::vector<uint8_t> read_bytes(BlockDevice& dev, uint64_t offset, size_t len) {
    std::vector<uint8_t> v(len);
    if (len) read_exact(dev, offset, v.data(), len);
    return v;
}

SubDevice::SubDevice(std::shared_ptr<BlockDevice> parent, uint64_t offset, uint64_t length)
    : parent_(std::move(parent)), offset_(offset), length_(length) {
    if (!range_within(offset, length, parent_->size())) {
        // Clamp a partition that claims to extend past the disk end (common on
        // truncated images); the remainder is simply unreadable.
        length_ = offset < parent_->size() ? parent_->size() - offset : 0;
    }
}

IoResult SubDevice::read_at(uint64_t offset, void* buf, size_t len) {
    if (offset >= length_) return {IoStatus::OutOfRange, 0, 0};
    size_t n = size_t(std::min<uint64_t>(len, length_ - offset));
    IoResult r = parent_->read_at(offset_ + offset, buf, n);
    return r;
}

IoResult MemoryDevice::read_at(uint64_t offset, void* buf, size_t len) {
    if (offset >= data_.size()) return {IoStatus::OutOfRange, 0, 0};
    size_t n = size_t(std::min<uint64_t>(len, data_.size() - offset));
    std::memcpy(buf, data_.data() + offset, n);
    return {IoStatus::Ok, n, 0};
}

// ---------------------------------------------------------------------------
// Platform implementation
// ---------------------------------------------------------------------------
namespace {

#ifdef _WIN32

IoStatus classify_win_error(DWORD e) {
    switch (e) {
    case ERROR_CRC:
    case ERROR_SECTOR_NOT_FOUND:
    case ERROR_READ_FAULT:
    case ERROR_IO_DEVICE:
    case ERROR_SEEK:
    case ERROR_GEN_FAILURE:
        return IoStatus::ReadError;
    case ERROR_DEVICE_NOT_CONNECTED:
    case ERROR_NO_SUCH_DEVICE:
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_NOT_READY:
    case ERROR_DEV_NOT_EXIST:
    case ERROR_DEVICE_REMOVED:
    case ERROR_INVALID_HANDLE:
        return IoStatus::DeviceGone;
    default:
        return IoStatus::Other;
    }
}

class WinDevice : public BlockDevice {
public:
    WinDevice(HANDLE h, std::string path, bool raw, int64_t disk_no)
        : h_(h), path_(std::move(path)), raw_(raw), disk_no_(disk_no) {
        if (raw_) {
            DISK_GEOMETRY_EX geo{};
            DWORD br = 0;
            if (DeviceIoControl(h_, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, nullptr, 0, &geo, sizeof(geo), &br, nullptr))
                logical_ = geo.Geometry.BytesPerSector ? geo.Geometry.BytesPerSector : 512;
            GET_LENGTH_INFORMATION li{};
            if (DeviceIoControl(h_, IOCTL_DISK_GET_LENGTH_INFO, nullptr, 0, &li, sizeof(li), &br, nullptr))
                size_ = uint64_t(li.Length.QuadPart);
            else
                size_ = uint64_t(geo.DiskSize.QuadPart);
            STORAGE_PROPERTY_QUERY q{};
            q.PropertyId = StorageAccessAlignmentProperty;
            q.QueryType = PropertyStandardQuery;
            STORAGE_ACCESS_ALIGNMENT_DESCRIPTOR ad{};
            if (DeviceIoControl(h_, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), &ad, sizeof(ad), &br, nullptr) &&
                ad.BytesPerPhysicalSector)
                physical_ = ad.BytesPerPhysicalSector;
            else
                physical_ = logical_;
        } else {
            LARGE_INTEGER sz{};
            GetFileSizeEx(h_, &sz);
            size_ = uint64_t(sz.QuadPart);
            logical_ = physical_ = 512;
        }
        if (logical_ < 512 || logical_ > 65536 || !is_power_of_two(logical_)) logical_ = 512;
    }
    ~WinDevice() override { if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_); }

    uint64_t size() const override { return size_; }
    uint32_t logical_sector_size() const override { return logical_; }
    uint32_t physical_sector_size() const override { return physical_; }
    std::string path() const override { return path_; }
    bool is_physical_disk() const override { return raw_; }
    int64_t physical_disk_number() const override { return disk_no_; }

    IoResult read_at(uint64_t offset, void* buf, size_t len) override {
        if (offset >= size_) return {IoStatus::OutOfRange, 0, 0};
        len = size_t(std::min<uint64_t>(len, size_ - offset));
        if (!raw_) return raw_read(offset, buf, len);
        // Raw devices require sector-aligned offset and length.
        uint64_t a_off = offset - offset % logical_;
        uint64_t a_end = div_round_up(offset + len, logical_) * logical_;
        if (a_end > size_) a_end = size_;
        size_t a_len = size_t(a_end - a_off);
        if (a_off == offset && a_len == len && (reinterpret_cast<uintptr_t>(buf) % logical_) == 0)
            return raw_read(offset, buf, len);
        if (bounce_.size() < a_len + logical_) bounce_.resize(a_len + logical_);
        uint8_t* aligned = bounce_.data();
        uintptr_t mis = reinterpret_cast<uintptr_t>(aligned) % logical_;
        if (mis) aligned += logical_ - mis;
        IoResult r = raw_read(a_off, aligned, a_len);
        if (r.status != IoStatus::Ok) return r;
        size_t skip = size_t(offset - a_off);
        size_t avail = r.bytes > skip ? r.bytes - skip : 0;
        size_t n = std::min(len, avail);
        std::memcpy(buf, aligned + skip, n);
        return {IoStatus::Ok, n, 0};
    }

private:
    IoResult raw_read(uint64_t offset, void* buf, size_t len) {
        size_t done = 0;
        while (done < len) {
            DWORD chunk = DWORD(std::min<size_t>(len - done, 64u * 1024 * 1024));
            OVERLAPPED ov{};
            uint64_t o = offset + done;
            ov.Offset = DWORD(o & 0xFFFFFFFFu);
            ov.OffsetHigh = DWORD(o >> 32);
            DWORD got = 0;
            if (!ReadFile(h_, static_cast<uint8_t*>(buf) + done, chunk, &got, &ov)) {
                DWORD e = GetLastError();
                if (e == ERROR_HANDLE_EOF) break;
                return {classify_win_error(e), done, int(e)};
            }
            if (got == 0) break;
            done += got;
        }
        return {IoStatus::Ok, done, 0};
    }

    HANDLE h_;
    std::string path_;
    bool raw_;
    int64_t disk_no_;
    uint64_t size_ = 0;
    uint32_t logical_ = 512, physical_ = 512;
    std::vector<uint8_t> bounce_;
};

#else  // POSIX

IoStatus classify_errno(int e) {
    switch (e) {
    case EIO: return IoStatus::ReadError;
    case ENODEV: case ENXIO: case ENOENT: case EBADF: return IoStatus::DeviceGone;
    default: return IoStatus::Other;
    }
}

class PosixDevice : public BlockDevice {
public:
    PosixDevice(int fd, std::string path, bool blockdev) : fd_(fd), path_(std::move(path)), blockdev_(blockdev) {
        struct stat st{};
        fstat(fd_, &st);
        if (blockdev_) {
#ifdef __linux__
            uint64_t sz = 0;
            if (ioctl(fd_, BLKGETSIZE64, &sz) == 0) size_ = sz;
            int ss = 0;
            if (ioctl(fd_, BLKSSZGET, &ss) == 0 && ss > 0) logical_ = uint32_t(ss);
            unsigned int ps = 0;
            if (ioctl(fd_, BLKPBSZGET, &ps) == 0 && ps > 0) physical_ = ps; else physical_ = logical_;
#endif
            if (!size_) { off_t e = lseek(fd_, 0, SEEK_END); if (e > 0) size_ = uint64_t(e); }
        } else {
            size_ = uint64_t(st.st_size);
        }
    }
    ~PosixDevice() override { if (fd_ >= 0) close(fd_); }
    uint64_t size() const override { return size_; }
    uint32_t logical_sector_size() const override { return logical_; }
    uint32_t physical_sector_size() const override { return physical_; }
    std::string path() const override { return path_; }
    bool is_physical_disk() const override { return blockdev_; }

    IoResult read_at(uint64_t offset, void* buf, size_t len) override {
        if (offset >= size_) return {IoStatus::OutOfRange, 0, 0};
        len = size_t(std::min<uint64_t>(len, size_ - offset));
        size_t done = 0;
        while (done < len) {
            ssize_t r = pread(fd_, static_cast<uint8_t*>(buf) + done, len - done, off_t(offset + done));
            if (r < 0) {
                if (errno == EINTR) continue;
                return {classify_errno(errno), done, errno};
            }
            if (r == 0) break;
            done += size_t(r);
        }
        return {IoStatus::Ok, done, 0};
    }

private:
    int fd_;
    std::string path_;
    bool blockdev_;
    uint64_t size_ = 0;
    uint32_t logical_ = 512, physical_ = 512;
};
#endif

} // namespace

std::unique_ptr<BlockDevice> open_read_only(const std::string& utf8_path) {
#ifdef _WIN32
    std::wstring w = utf8_to_wide(utf8_path);
    // Read-only access. FILE_SHARE_WRITE is required to open a disk that the
    // OS has mounted; it does not grant *us* any write access.
    HANDLE h = CreateFileW(w.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        throw IoError(e == ERROR_ACCESS_DENIED ? IoStatus::Other : classify_win_error(e), 0, int(e),
                      e == ERROR_ACCESS_DENIED ? "access denied (administrator rights are required for physical disks)"
                                               : "cannot open source read-only");
    }
    bool raw = false;
    int64_t disk_no = -1;
    std::string lower = utf8_path;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return char(::tolower(c)); });
    if (lower.rfind("\\\\.\\", 0) == 0 || lower.rfind("\\\\?\\globalroot", 0) == 0) {
        raw = true;
        STORAGE_DEVICE_NUMBER sdn{};
        DWORD br = 0;
        if (DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0, &sdn, sizeof(sdn), &br, nullptr))
            disk_no = sdn.DeviceNumber;
    }
    return std::make_unique<WinDevice>(h, utf8_path, raw, disk_no);
#else
    int fd = ::open(utf8_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) throw IoError(classify_errno(errno), 0, errno, "cannot open source read-only: " + utf8_path);
    struct stat st{};
    fstat(fd, &st);
    return std::make_unique<PosixDevice>(fd, utf8_path, S_ISBLK(st.st_mode));
#endif
}

} // namespace arsh
