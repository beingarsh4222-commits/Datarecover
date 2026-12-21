#pragma once
#include "../carve/formats.hpp"
#include "../fs/types.hpp"
#include "../io/device.hpp"
#include <string>

namespace arsh {

// Final, evidence-based recovery status shown to the user.
enum class RecoveryStatus {
    NotAnalyzed = 0,          // only a quick header check was done so far
    Verified,                 // all data present and readable; format validated (or no validator exists)
    PartiallyRecoverable,     // real data present, but parts are zero-filled, unreadable, missing, reused or incomplete
    Corrupted,                // data present but it is not intact (CRC errors, wrong content: overwritten)
    ZeroFilled,               // every data block reads as zeros (typical SSD TRIM)
    MetadataOnly,             // name/size known, but no data location exists any more
    Unrecoverable,            // unreadable, encrypted or unsupported
};
const char* recovery_status_name(RecoveryStatus s);

// Measured availability of a file's data (whole-file read).
struct Availability {
    uint64_t size = 0;
    uint64_t mapped = 0;          // bytes covered by extents / resident data
    uint64_t readable_nonzero = 0;// bytes in readable sectors that are not all zero
    uint64_t zero_bytes = 0;      // bytes in readable 512-byte sectors that are entirely zero
    uint64_t unreadable = 0;      // bytes in sectors that returned read errors
    uint64_t missing = 0;         // bytes beyond the mapped extents
    uint64_t sparse = 0;          // sparse runs / bytes past the valid data length (legitimately zero)
    uint64_t zero_regions = 0;    // contiguous zero-filled ranges
    uint64_t first_zero = UINT64_MAX;
    bool complete = false;        // the whole file was read
    bool device_gone = false;
};

struct VerifyResult {
    Verification verdict = Verification::NotChecked;
    int confidence = 0;
    std::string note;
    FileType detected = FileType::Unknown;
    RecoveryStatus status = RecoveryStatus::NotAnalyzed;
    Availability avail;
    std::string basis;            // human readable evidence behind status/confidence
};

// Reads every byte of the entry (tolerating bad sectors) and measures it.
Availability analyze_availability(BlockDevice& volume, const FsEntry& e, const ProgressFn& progress = {});

// Combines format validation and measured availability into one status,
// with a confidence derived from the evidence (not an arbitrary number).
RecoveryStatus classify(Verification v, const Availability& a, const FsEntry* e, int* confidence, std::string* basis);
RecoveryStatus classify_carved(Verification v, bool fragmented, bool size_estimated, FileType t, int* confidence, std::string* basis);

// Reads a filesystem entry's data and checks it before it is offered as
// recoverable: zero-filled (TRIM), mismatching signature (overwritten),
// structure validation for supported types. `deep` validates the whole file;
// otherwise only the beginning is checked (fast, used during Quick Scan).
VerifyResult verify_entry(BlockDevice& volume, const FsEntry& e, bool deep);

struct RecoverResult {
    bool ok = false;
    std::string error;
    std::string output_path;
    uint64_t bytes_written = 0;
    uint64_t unreadable_bytes = 0;     // zero-filled because of read errors
    std::string sha256;                // of the written file
    bool hash_verified = false;        // re-read output matched the stream hash
    Verification verdict = Verification::NotChecked; // output format validation
    std::string note;
    uint64_t zero_bytes = 0;           // zero-filled 512-byte sectors in the output (excluding unreadable fill)
    RecoveryStatus status = RecoveryStatus::NotAnalyzed;
};

// Writes `size` bytes coming from `src` to a new file in dest_dir. Never
// overwrites: name collisions get " (n)" suffixes. Writes to a temporary
// ".arshpart" file first and renames it when complete.
RecoverResult write_recovered(Source& src, uint64_t size, const std::string& dest_dir, const std::string& file_name,
                              FileType type, const ProgressFn& progress);

RecoverResult recover_entry(BlockDevice& volume, const FsEntry& e, const std::string& dest_dir,
                            const std::string& file_name, const ProgressFn& progress);

RecoverResult recover_range(BlockDevice& dev, uint64_t offset, uint64_t length, FileType type,
                            const std::string& dest_dir, const std::string& file_name, const ProgressFn& progress);

} // namespace arsh
