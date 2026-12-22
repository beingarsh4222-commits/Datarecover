// Lost partition search: finds NTFS, FAT12/16/32 and exFAT volumes by their
// boot sectors (primary or backup copies) anywhere on a disk, including
// volumes whose partition-table entry was deleted or overwritten.
#pragma once
#include "../io/device.hpp"
#include "partition.hpp"
#include "types.hpp"
#include <string>
#include <vector>

namespace arsh {

struct LostPartition {
    uint64_t offset = 0;      // bytes from disk start
    uint64_t length = 0;      // bytes, from the boot sector
    FsKind fs = FsKind::Unknown;
    std::string label;
    std::string found_by;     // "boot sector" or "backup boot sector"
    bool in_table = false;    // matches an entry of the current partition table
    int table_index = 0;      // that entry's index
    bool overlaps_table = false; // lies inside / overlaps a current partition (may be an old volume or a nested image)
    bool truncated = false;   // extends beyond the end of the disk
    std::string evidence;     // what was checked to accept it
};

// Scans [start, end) of the disk sector by sector (sequential large reads).
// A candidate is only reported when its filesystem metadata checks out
// (NTFS: $MFT record 0; FAT: media byte in FAT[0]; exFAT: boot checksum).
std::vector<LostPartition> find_lost_partitions(BlockDevice& disk, uint64_t start, uint64_t end,
                                                const ProgressFn& progress, bool* cancelled = nullptr);

} // namespace arsh
