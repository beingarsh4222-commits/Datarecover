#pragma once
#include "../carve/formats.hpp"
#include "../fs/types.hpp"
#include "../io/device.hpp"
#include <string>

namespace arsh {

struct VerifyResult {
    Verification verdict = Verification::NotChecked;
    int confidence = 0;
    std::string note;
    FileType detected = FileType::Unknown;
};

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
