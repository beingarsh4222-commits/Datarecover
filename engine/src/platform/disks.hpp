#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace arsh {

struct VolumeInfo {
    std::string mount;      // "E:\\" or "/media/usb"
    std::string label;
    std::string fs;
    uint64_t offset = 0;    // bytes from disk start (when known)
    uint64_t length = 0;
};

struct DiskInfo {
    int64_t number = -1;
    std::string path;       // \\.\PhysicalDriveN or /dev/sdX
    std::string model;
    std::string serial;
    std::string bus;        // USB, NVMe, SATA, SCSI, SD, Virtual, ...
    uint64_t size = 0;
    uint32_t logical_sector = 512;
    uint32_t physical_sector = 512;
    bool removable = false;
    bool external = false;  // USB / SD / removable
    bool ssd = false;       // no seek penalty / non-rotational
    bool trim = false;      // TRIM supported (deleted data likely zeroed)
    bool system = false;    // holds the running OS
    std::vector<VolumeInfo> volumes;
};

// Enumerates physical disks without opening them for reading. Does not need
// administrator rights on Windows (query-only handles).
std::vector<DiskInfo> enumerate_disks();

} // namespace arsh
