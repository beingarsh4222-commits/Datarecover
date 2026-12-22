// Independent read-only HFS+ / HFSX parser (Apple TN1150): volume header,
// extents overflow B-tree, catalog B-tree (folders, files, threads), forks,
// and deleted catalog records left in leaf-node free space.
#pragma once
#include "../io/device.hpp"
#include "types.hpp"

namespace arsh {

struct HfsVolume {
    bool hfsx = false;
    uint32_t block_size = 0;
    uint32_t total_blocks = 0;
    uint32_t file_count = 0, folder_count = 0;
    bool journaled = false;
};

HfsVolume parse_hfsplus_header(const uint8_t* vh, size_t len); // the 512 bytes at volume offset 1024
FsScanResult scan_hfsplus(BlockDevice& volume, const ProgressFn& progress);

} // namespace arsh
