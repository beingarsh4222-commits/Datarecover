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
    int fat_bits = 32;            // 12, 16 or 32 (decided by cluster count, as the FAT specification requires)
    uint64_t root_dir_offset = 0; // FAT12/16: fixed root directory region (bytes)
    uint32_t root_dir_bytes = 0;
};

// Accepts FAT12, FAT16 and FAT32 boot sectors.
Fat32Boot parse_fat_boot(const uint8_t* sector, size_t len);
// FAT32 only (kept for callers that need exactly FAT32).
Fat32Boot parse_fat32_boot(const uint8_t* sector, size_t len);
// Scans FAT12, FAT16 or FAT32 volumes (the variant is read from the boot sector).
FsScanResult scan_fat(BlockDevice& volume, const ProgressFn& progress);
uint8_t fat_lfn_checksum(const uint8_t short_name[11]);
FsScanResult scan_fat32(BlockDevice& volume, const ProgressFn& progress);

} // namespace arsh
