#pragma once
#include "../io/device.hpp"
#include "formats.hpp"
#include <functional>
#include <set>
#include <string>

namespace arsh {

struct CarveOptions {
    uint64_t start = 0;                 // resume offset (bytes)
    uint64_t end = UINT64_MAX;          // exclusive
    uint32_t alignment = 512;           // file starts are searched on these boundaries
    uint32_t chunk = 4u << 20;          // read size
    std::set<FileType> types;           // empty = all except TXT
    bool include_text = false;          // TXT carving is noisy; opt-in
    bool hash = true;                   // SHA-256 for duplicate detection
    uint64_t hash_limit = 256ull << 20; // don't hash larger carves
    bool skip_inside_valid = true;      // don't re-carve inside verified files (e.g. thumbnails)
};

struct CarvedFile {
    uint64_t id = 0;
    FileType type = FileType::Unknown;
    uint64_t offset = 0;   // on the scanned device
    uint64_t length = 0;
    Validation validation;
    bool overlaps_other_header = false;
    std::string sha256;
    int64_t duplicate_of = -1;
};

struct CarveStats {
    uint64_t bytes_scanned = 0;
    uint64_t next_offset = 0;      // where a resumed scan should start
    uint64_t found = 0;
    uint64_t unreadable_sectors = 0;
    bool cancelled = false;
};

using FoundFn = std::function<void(const CarvedFile&)>;

// Scans [start, end) of `dev`. Never writes. Throws IoError(DeviceGone) if the
// device disappears; all other read errors are skipped and counted.
CarveStats carve(BlockDevice& dev, const CarveOptions& opt, const ProgressFn& progress, const FoundFn& found);

} // namespace arsh
