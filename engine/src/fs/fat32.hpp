#pragma once
#include "../io/device.hpp"
#include "types.hpp"

namespace arsh {

struct Fat32Boot {
    uint32_t bytes_per_sector = 0;
    uint32_t sectors_per_cluster = 0;
    uint32_t cluster_size = 0;
    uint32_t reserved_sectors = 0;
    uint32_t num_fats = 0;
    uint32_t fat_sectors = 0;
    uint64_t total_sectors = 0;
    uint32_t root_cluster = 0;
    uint64_t fat_offset = 0;   // bytes
    uint64_t data_offset = 0;  // bytes, cluster #2
    uint32_t cluster_count = 0;
    std::string label;
};

Fat32Boot parse_fat32_boot(const uint8_t* sector, size_t len);
uint8_t fat_lfn_checksum(const uint8_t short_name[11]);
FsScanResult scan_fat32(BlockDevice& volume, const ProgressFn& progress);

} // namespace arsh
