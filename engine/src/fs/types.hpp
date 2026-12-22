#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace arsh {

enum class FsKind { Unknown = 0, NTFS, FAT32, ExFAT, FAT16, FAT12, BitLocker, ReFS, Ext4, HFSPlus, APFS };
const char* fs_name(FsKind k);

// Byte range on the *volume* device. sparse ranges read as zeros.
struct Extent {
    uint64_t offset = 0;
    uint64_t length = 0;
    bool sparse = false;
};

// Result of checking a candidate's contents before it is offered as
// recoverable. Nothing is labelled recoverable without one of these checks.
enum class Verification {
    NotChecked = 0,
    HeaderValid = 1,      // signature matches the file type, data readable
    StructureValid = 2,   // full format validator passed
    NoValidator = 3,      // readable, non-zero, but type has no validator (e.g. TXT)
    Zeroed = 4,           // data reads back as zeros (typical after SSD TRIM)
    Mismatch = 5,         // contents do not match the file type: likely overwritten
    Unreadable = 6,       // read errors
    Unsupported = 7,      // compressed / encrypted NTFS stream
    Truncated = 8,        // structure starts valid but ends early / fragmented
    Corrupted = 9,        // structure complete but content checks fail (CRC errors, broken objects)
};
const char* verification_name(Verification v);

struct FsEntry {
    uint64_t id = 0;            // MFT record number / directory-entry position
    uint64_t parent_id = 0;
    std::string name;
    std::string path;           // full path inside the volume, '\\' separated
    bool is_dir = false;
    bool deleted = false;
    uint64_t size = 0;
    uint64_t valid_size = UINT64_MAX; // bytes past this read as zeros (NTFS initialized size, exFAT ValidDataLength)
    std::vector<Extent> extents;
    bool resident = false;      // NTFS resident data (stored in `resident_data`)
    std::vector<uint8_t> resident_data;
    int64_t created = 0;        // Unix seconds, 0 = unknown
    int64_t modified = 0;
    bool compressed = false;
    uint32_t compression_unit = 0; // bytes per NTFS LZNT1 compression unit (0 = not decodable / not compressed)
    bool encrypted = false;
    bool is_stream = false;      // NTFS alternate data stream; name is "file:stream"
    bool size_unknown = false;   // only the name survived: size and data location are unknown (never "empty")
    bool alloc_conflict = false; // a data cluster is now allocated to another file
    bool assumed_contiguous = false; // FAT/exFAT deleted file without chain
    bool orphan = false;         // parent directory could not be resolved
    std::string note;
    Verification verification = Verification::NotChecked;
};

// Progress returns false to request cancellation.
using ProgressFn = std::function<bool(uint64_t done, uint64_t total)>;

struct FsScanResult {
    FsKind kind = FsKind::Unknown;
    uint32_t cluster_size = 0;
    uint64_t total_clusters = 0;
    std::string label;
    std::vector<FsEntry> entries;
    std::vector<std::string> warnings; // corrupted metadata that was skipped
    bool cancelled = false;
};

} // namespace arsh
