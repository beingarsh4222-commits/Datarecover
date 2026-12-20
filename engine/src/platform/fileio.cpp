#include "fileio.hpp"
#include "utf.hpp"
#include <algorithm>
#include <cstring>
#include <set>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#else
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <fstream>
#endif

namespace arsh {

char path_sep() {
#ifdef _WIN32
    return '\\';
#else
    return '/';
#endif
}

std::string join_path(const std::string& dir, const std::string& name) {
    if (dir.empty()) return name;
    char last = dir.back();
    if (last == '/' || last == '\\') return dir + name;
    return dir + path_sep() + name;
}

OutFile::~OutFile() { close(); }

#ifdef _WIN32

std::unique_ptr<OutFile> OutFile::create_new(const std::string& p, std::string* err) {
    HANDLE h = CreateFileW(utf8_to_wide(p).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (err) *err = GetLastError() == ERROR_FILE_EXISTS ? "file already exists" : "cannot create file (error " + std::to_string(GetLastError()) + ")";
        return nullptr;
    }
    std::unique_ptr<OutFile> f(new OutFile());
    f->h_ = h;
    return f;
}

std::unique_ptr<OutFile> OutFile::open_existing(const std::string& p, std::string* err) {
    HANDLE h = CreateFileW(utf8_to_wide(p).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { if (err) *err = "cannot open file for resume"; return nullptr; }
    std::unique_ptr<OutFile> f(new OutFile());
    f->h_ = h;
    return f;
}

bool OutFile::write_at(uint64_t off, const void* p, size_t n) {
    const uint8_t* b = static_cast<const uint8_t*>(p);
    while (n) {
        DWORD chunk = DWORD(std::min<size_t>(n, 64u << 20));
        OVERLAPPED ov{};
        ov.Offset = DWORD(off & 0xFFFFFFFFu);
        ov.OffsetHigh = DWORD(off >> 32);
        DWORD w = 0;
        if (!WriteFile(h_, b, chunk, &w, &ov) || w != chunk) return false;
        b += w; n -= w; off += w;
    }
    pos_ = std::max(pos_, off);
    return true;
}
bool OutFile::append(const void* p, size_t n) { return write_at(pos_, p, n); }
bool OutFile::flush() { return h_ && FlushFileBuffers(h_); }
void OutFile::close() { if (h_) { CloseHandle(h_); h_ = nullptr; } }

bool file_exists(const std::string& p) { return GetFileAttributesW(utf8_to_wide(p).c_str()) != INVALID_FILE_ATTRIBUTES; }
bool make_dirs(const std::string& d) {
    std::wstring w = utf8_to_wide(d);
    for (size_t i = 3; i <= w.size(); ++i) {
        if (i == w.size() || w[i] == L'\\' || w[i] == L'/') {
            std::wstring sub = w.substr(0, i);
            if (!CreateDirectoryW(sub.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
                DWORD a = GetFileAttributesW(sub.c_str());
                if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY)) return false;
            }
        }
    }
    return true;
}
bool remove_file(const std::string& p) { return DeleteFileW(utf8_to_wide(p).c_str()) != 0; }
bool rename_no_replace(const std::string& a, const std::string& b) {
    return MoveFileExW(utf8_to_wide(a).c_str(), utf8_to_wide(b).c_str(), MOVEFILE_WRITE_THROUGH) != 0;
}
bool rename_replace(const std::string& a, const std::string& b) {
    return MoveFileExW(utf8_to_wide(a).c_str(), utf8_to_wide(b).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}
bool same_file(const std::string& a, const std::string& b) {
    auto info = [](const std::string& p, BY_HANDLE_FILE_INFORMATION& i) {
        HANDLE h = CreateFileW(utf8_to_wide(p).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        bool ok = GetFileInformationByHandle(h, &i) != 0;
        CloseHandle(h);
        return ok;
    };
    BY_HANDLE_FILE_INFORMATION x{}, y{};
    if (!info(a, x) || !info(b, y)) return false;
    return x.dwVolumeSerialNumber == y.dwVolumeSerialNumber && x.nFileIndexHigh == y.nFileIndexHigh && x.nFileIndexLow == y.nFileIndexLow;
}

// Physical disk numbers backing the volume that contains `path`.
static std::set<int64_t> disks_of_path(const std::string& path, std::string* detail) {
    std::set<int64_t> out;
    wchar_t vol[MAX_PATH] = {};
    if (!GetVolumePathNameW(utf8_to_wide(path).c_str(), vol, MAX_PATH)) return out;
    wchar_t guid[MAX_PATH] = {};
    if (!GetVolumeNameForVolumeMountPointW(vol, guid, MAX_PATH)) return out;
    std::wstring g = guid;
    if (!g.empty() && g.back() == L'\\') g.pop_back();
    HANDLE h = CreateFileW(g.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return out;
    std::vector<uint8_t> buf(sizeof(VOLUME_DISK_EXTENTS) + 32 * sizeof(DISK_EXTENT));
    DWORD br = 0;
    if (DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, buf.data(), DWORD(buf.size()), &br, nullptr)) {
        auto* e = reinterpret_cast<VOLUME_DISK_EXTENTS*>(buf.data());
        for (DWORD i = 0; i < e->NumberOfDiskExtents; ++i) out.insert(e->Extents[i].DiskNumber);
    }
    CloseHandle(h);
    if (detail) *detail = wide_to_utf8(vol);
    return out;
}

DestCheck check_destination(const std::string& source_path, bool source_is_disk, int64_t source_disk_no,
                            const std::string& dest_dir, std::string* detail) {
    DWORD a = GetFileAttributesW(utf8_to_wide(dest_dir).c_str());
    if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY)) return DestCheck::NotFound;
    std::set<int64_t> dest = disks_of_path(dest_dir, detail);
    if (source_is_disk) {
        if (source_disk_no < 0) return DestCheck::Unknown;
        if (dest.empty()) return DestCheck::Unknown;
        return dest.count(source_disk_no) ? DestCheck::SameDisk : DestCheck::Ok;
    }
    (void)source_path;
    return DestCheck::Ok;
}

#else  // POSIX

std::unique_ptr<OutFile> OutFile::create_new(const std::string& p, std::string* err) {
    int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) { if (err) *err = errno == EEXIST ? "file already exists" : std::string("cannot create file: ") + std::strerror(errno); return nullptr; }
    std::unique_ptr<OutFile> f(new OutFile());
    f->fd_ = fd;
    return f;
}
std::unique_ptr<OutFile> OutFile::open_existing(const std::string& p, std::string* err) {
    int fd = ::open(p.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) { if (err) *err = "cannot open file for resume"; return nullptr; }
    std::unique_ptr<OutFile> f(new OutFile());
    f->fd_ = fd;
    struct stat st{};
    if (fstat(fd, &st) == 0) f->pos_ = uint64_t(st.st_size);
    return f;
}
bool OutFile::write_at(uint64_t off, const void* p, size_t n) {
    const uint8_t* b = static_cast<const uint8_t*>(p);
    uint64_t o = off;
    while (n) {
        ssize_t w = pwrite(fd_, b, n, off_t(o));
        if (w < 0) { if (errno == EINTR) continue; return false; }
        b += w; n -= size_t(w); o += uint64_t(w);
    }
    pos_ = std::max(pos_, o);
    return true;
}
bool OutFile::append(const void* p, size_t n) { return write_at(pos_, p, n); }
bool OutFile::flush() { return fd_ >= 0 && fsync(fd_) == 0; }
void OutFile::close() { if (fd_ >= 0) { ::close(fd_); fd_ = -1; } }

bool file_exists(const std::string& p) { struct stat st{}; return ::stat(p.c_str(), &st) == 0; }
bool make_dirs(const std::string& d) {
    for (size_t i = 1; i <= d.size(); ++i) {
        if (i == d.size() || d[i] == '/') {
            std::string sub = d.substr(0, i);
            if (::mkdir(sub.c_str(), 0755) != 0 && errno != EEXIST) return false;
        }
    }
    struct stat st{};
    return ::stat(d.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}
bool remove_file(const std::string& p) { return ::unlink(p.c_str()) == 0; }
bool rename_no_replace(const std::string& a, const std::string& b) {
    // link() fails with EEXIST if the target exists: an atomic no-replace rename.
    if (::link(a.c_str(), b.c_str()) != 0) return false;
    ::unlink(a.c_str());
    return true;
}
bool rename_replace(const std::string& a, const std::string& b) { return ::rename(a.c_str(), b.c_str()) == 0; }
bool same_file(const std::string& a, const std::string& b) {
    struct stat x{}, y{};
    if (::stat(a.c_str(), &x) != 0 || ::stat(b.c_str(), &y) != 0) return false;
    return x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}

static std::string whole_disk_of(dev_t d) {
    char p[64];
    std::snprintf(p, sizeof p, "/sys/dev/block/%u:%u", major(d), minor(d));
    char real[PATH_MAX];
    if (!realpath(p, real)) return {};
    std::string r = real;
    if (file_exists(r + "/partition")) r = r.substr(0, r.find_last_of('/'));
    return r;
}

DestCheck check_destination(const std::string& source_path, bool source_is_disk, int64_t, const std::string& dest_dir,
                            std::string* detail) {
    struct stat ds{}, ss{};
    if (::stat(dest_dir.c_str(), &ds) != 0 || !S_ISDIR(ds.st_mode)) return DestCheck::NotFound;
    if (::stat(source_path.c_str(), &ss) != 0) return DestCheck::Unknown;
    if (source_is_disk && S_ISBLK(ss.st_mode)) {
        std::string a = whole_disk_of(ss.st_rdev), b = whole_disk_of(ds.st_dev);
        if (detail) *detail = b;
        if (a.empty() || b.empty()) return DestCheck::Unknown;
        return a == b ? DestCheck::SameDisk : DestCheck::Ok;
    }
    return DestCheck::Ok;
}

#endif

std::string unique_path(const std::string& dir, const std::string& name) {
    std::string base = name, ext;
    auto dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0) { base = name.substr(0, dot); ext = name.substr(dot); }
    std::string p = join_path(dir, name);
    for (int i = 1; file_exists(p) && i < 100000; ++i) p = join_path(dir, base + " (" + std::to_string(i) + ")" + ext);
    return p;
}

} // namespace arsh
