#pragma once
#include "../io/device.hpp"
#include "types.hpp"
#include <cstdint>
#include <vector>

namespace arsh {

struct NtfsBoot {
    uint32_t bytes_per_sector = 0;
    uint32_t cluster_size = 0;
    uint64_t total_sectors = 0;
    uint64_t total_clusters = 0;
    uint64_t mft_lcn = 0;
    uint64_t mftmirr_lcn = 0;
    uint32_t record_size = 0;
};

// Parses and validates an NTFS boot sector. Throws ParseError.
NtfsBoot parse_ntfs_boot(const uint8_t* sector, size_t len);

// Applies the NTFS update-sequence (fixup) array in place. Returns false when
// the record is torn (a sector's trailing USN does not match).
bool ntfs_apply_fixups(uint8_t* rec, size_t len);

// Decodes an NTFS data-run list. Clusters are validated against
// total_clusters. Throws ParseError on malformed runs.
struct NtfsRun { uint64_t vcn; uint64_t lcn; uint64_t length; bool sparse; };
std::vector<NtfsRun> ntfs_decode_runs(const uint8_t* p, size_t len, uint64_t start_vcn, uint64_t total_clusters);

// Scans the whole MFT: live and deleted files, directory reconstruction,
// cluster mapping and allocation-conflict detection.
FsScanResult scan_ntfs(BlockDevice& volume, const ProgressFn& progress);

} // namespace arsh
