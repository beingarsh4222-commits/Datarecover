// Output-file helpers. Every output is created with "create new" semantics,
// so existing files are never silently overwritten.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace arsh {

class OutFile {
public:
    ~OutFile();
    // Creates a brand-new file; fails if it already exists.
    static std::unique_ptr<OutFile> create_new(const std::string& utf8_path, std::string* err);
    // Opens an existing file for writing without truncation (image resume only).
    static std::unique_ptr<OutFile> open_existing(const std::string& utf8_path, std::string* err);
    bool write_at(uint64_t off, const void* p, size_t n);
    bool append(const void* p, size_t n);
    bool flush();
    void close();
    uint64_t position() const { return pos_; }

private:
    OutFile() = default;
#ifdef _WIN32
    void* h_ = nullptr;
#else
    int fd_ = -1;
#endif
    uint64_t pos_ = 0;
};

bool file_exists(const std::string& utf8_path);
bool make_dirs(const std::string& utf8_dir);
bool remove_file(const std::string& utf8_path);
// Atomically renames; fails (returns false) if `to` exists.
bool rename_no_replace(const std::string& from, const std::string& to);
// Replace-allowed rename, used only for our own state/map files.
bool rename_replace(const std::string& from, const std::string& to);
std::string join_path(const std::string& dir, const std::string& name);
char path_sep();

// Picks "name.ext", "name (1).ext", "name (2).ext" ... that does not exist.
std::string unique_path(const std::string& dir, const std::string& file_name);

// Returns true when both paths refer to the same file (after normalisation).
bool same_file(const std::string& a, const std::string& b);

enum class DestCheck { Ok = 0, SameDisk = 1, SameAsSource = 2, NotFound = 3, Unknown = 4 };
// Checks that `dest_dir` does not live on the same physical disk as the
// source device (`source_path` is the device or image path the engine opened).
DestCheck check_destination(const std::string& source_path, bool source_is_disk, int64_t source_disk_no,
                            const std::string& dest_dir, std::string* detail);

} // namespace arsh
