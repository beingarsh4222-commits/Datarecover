#pragma once
#include "../io/device.hpp"
#include "types.hpp"

namespace arsh {

struct ExfatBoot {
    uint32_t bytes_per_sector = 0;
    uint32_t cluster_size = 0;
    uint64_t volume_sectors = 0;
    uint64_t fat_offset = 0;     // bytes
    uint64_t fat_length = 0;     // bytes
    uint64_t heap_offset = 0;    // bytes
    uint32_t cluster_count = 0;
    uint32_t root_cluster = 0;
    uint8_t num_fats = 0;
};

// Parses the main boot sector; when `region` (12 sectors) is supplied, the
// boot-region checksum is validated too.
ExfatBoot parse_exfat_boot(const uint8_t* sector, size_t len);
bool exfat_boot_checksum_ok(const uint8_t* region, size_t len, uint32_t bytes_per_sector);
uint16_t exfat_entry_set_checksum(const uint8_t* entries, size_t count);
FsScanResult scan_exfat(BlockDevice& volume, const ProgressFn& progress);

} // namespace arsh
