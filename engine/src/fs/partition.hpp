#pragma once
#include "../io/device.hpp"
#include "types.hpp"
#include <string>
#include <vector>

namespace arsh {

struct PartitionInfo {
    int index = 0;
    std::string scheme;       // "MBR", "GPT" or "NONE" (unpartitioned volume)
    uint64_t offset = 0;      // bytes from disk start
    uint64_t length = 0;      // bytes
    uint8_t mbr_type = 0;
    std::string gpt_type;     // GUID string
    std::string gpt_name;
    std::string type_name;    // human readable
    FsKind fs = FsKind::Unknown;
    std::string label;
};

// Detects the filesystem from the first sectors of a volume.
FsKind detect_filesystem(BlockDevice& dev, uint64_t offset);

// Parses MBR / GPT. Malformed tables are tolerated: entries that point
// outside the disk are dropped and a warning is added.
std::vector<PartitionInfo> read_partitions(BlockDevice& dev, std::vector<std::string>* warnings = nullptr);

std::string guid_to_string(const uint8_t* g);

} // namespace arsh
