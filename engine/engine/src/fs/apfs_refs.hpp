// APFS and ReFS: identification only. These modules read the container /
// volume headers (read-only) so the user is told exactly what is on the disk
// (volume names, encryption, version). Listing and recovering files from APFS
// or ReFS is not implemented; Deep Scan (signature carving) still works there.
#pragma once
#include "../io/device.hpp"
#include "types.hpp"
#include <string>
#include <vector>

namespace arsh {

struct ApfsVolumeInfo {
    std::string name;
    uint16_t role = 0;
    bool encrypted = false;
    bool case_sensitive = false;
    uint64_t files = 0, directories = 0;
    uint64_t xid = 0;
};

struct ApfsContainerInfo {
    uint32_t block_size = 0;
    uint64_t block_count = 0;
    uint32_t declared_volumes = 0;           // non-zero entries in nx_fs_oid
    std::vector<ApfsVolumeInfo> volumes;     // volume superblocks found (checksum-verified)
};

// Fletcher-64 as used by every APFS object (block with its first 8 bytes as the stored checksum).
uint64_t apfs_fletcher64(const uint8_t* block, size_t len);
bool apfs_checksum_ok(const uint8_t* block, size_t len);

// Throws ParseError if the container superblock is missing or fails its checksum.
ApfsContainerInfo read_apfs_container(BlockDevice& volume, uint64_t scan_limit_bytes = 1ull << 30);

struct RefsInfo { uint32_t bytes_per_sector = 0, cluster_size = 0; uint8_t major = 0, minor = 0; uint64_t sectors = 0; };
RefsInfo read_refs_boot(BlockDevice& volume);

// Human-readable explanation used by Quick Scan when it meets these filesystems.
std::string describe_apfs(const ApfsContainerInfo& c);
std::string describe_refs(const RefsInfo& r);

} // namespace arsh
