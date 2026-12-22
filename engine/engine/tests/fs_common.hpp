#pragma once
#include "carve/source.hpp"
#include "fs/types.hpp"
#include "helpers.hpp"
#include "recovery/recovery.hpp"
#include <functional>

namespace th {

inline const arsh::FsEntry* find_entry(const arsh::FsScanResult& r, const std::string& path, bool want_deleted) {
    const arsh::FsEntry* best = nullptr;
    for (auto& e : r.entries) {
        if (e.is_dir || e.path != path) continue;
        if (e.deleted == want_deleted) return &e;
        best = &e;
    }
    return best;
}

// FAT overwrites the first byte of every deleted 8.3-only name component, so
// "\\old\\backup.zip" is found as "\\_ld\\_ackup.zip". A leading '_' in a
// recovered component matches any first character.
inline const arsh::FsEntry* find_fat_deleted(const arsh::FsScanResult& r, const std::string& want) {
    auto split = [](const std::string& p) {
        std::vector<std::string> v;
        std::string cur;
        for (char c : p) { if (c == '\\') { if (!cur.empty()) v.push_back(cur); cur.clear(); } else cur += c; }
        if (!cur.empty()) v.push_back(cur);
        return v;
    };
    auto w = split(want);
    for (auto& e : r.entries) {
        if (e.is_dir || !e.deleted) continue;
        auto g = split(e.path);
        if (g.size() != w.size()) continue;
        bool ok = true;
        for (size_t i = 0; i < g.size() && ok; ++i) {
            if (g[i] == w[i]) continue;
            ok = g[i].size() == w[i].size() && g[i][0] == '_' && g[i].substr(1) == w[i].substr(1);
        }
        if (ok) return &e;
    }
    return nullptr;
}

inline std::vector<uint8_t> read_entry(arsh::BlockDevice& vol, const arsh::FsEntry& e) {
    arsh::ExtentSource src(vol, e);
    std::vector<uint8_t> out(size_t(e.size));
    if (e.size && !src.read(0, out.data(), out.size())) return {};
    return out;
}

// Checks every file in the manifest: found, correct deleted flag and size,
// and the bytes read through the parsed metadata hash to the original.
inline void check_fs_fixture(const std::string& fixture, arsh::BlockDevice& vol, const arsh::FsScanResult& res,
                             int min_deleted = 5) {
    auto rows = manifest(fixture, "file");
    ASSERT_GT(rows.size(), 5u);
    int deleted_checked = 0;
    for (auto& row : rows) {
        const std::string& path = row.f[2];
        bool deleted = row.f[3] == "1";
        uint64_t size = std::stoull(row.f[4]);
        SCOPED_TRACE(fixture + " " + path);
        const arsh::FsEntry* e = find_entry(res, path, deleted);
        if (!e && deleted) e = find_fat_deleted(res, path);
        ASSERT_NE(e, nullptr) << "entry not found";
        EXPECT_EQ(e->deleted, deleted);
        EXPECT_EQ(e->size, size);
        auto data = read_entry(vol, *e);
        EXPECT_EQ(sha(data), row.f[5]) << "recovered bytes differ from the original";
        if (deleted) ++deleted_checked;
    }
    EXPECT_GE(deleted_checked, min_deleted);
}

} // namespace th
