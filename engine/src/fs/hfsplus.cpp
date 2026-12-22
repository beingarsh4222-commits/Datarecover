#include "hfsplus.hpp"
#include "../common/bytes.hpp"
#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace arsh {

namespace {
uint16_t be16(const uint8_t* p) { return uint16_t((p[0] << 8) | p[1]); }
uint32_t be32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
uint64_t be64(const uint8_t* p) { return (uint64_t(be32(p)) << 32) | be32(p + 4); }
int64_t hfs_time(uint32_t t) { return t > 2082844800u ? int64_t(t) - 2082844800 : 0; }

struct HfsExt { uint32_t start, count; };
struct Fork { uint64_t size = 0; uint32_t total_blocks = 0; HfsExt ext[8] = {}; };

Fork parse_fork(const uint8_t* p) {
    Fork f;
    f.size = be64(p);
    f.total_blocks = be32(p + 12);
    for (int i = 0; i < 8; ++i) f.ext[i] = {be32(p + 16 + 8 * i), be32(p + 20 + 8 * i)};
    return f;
}

std::string utf16be(const uint8_t* p, size_t units) {
    std::vector<uint8_t> le(units * 2);
    for (size_t i = 0; i < units; ++i) { le[2 * i] = p[2 * i + 1]; le[2 * i + 1] = p[2 * i]; }
    std::string s = utf16le_to_utf8(le.data(), units);
    // HFS+ stores the Finder's ':' as '/' (POSIX view); show it as Finder does.
    for (auto& c : s) if (c == '/') c = ':';
    return s;
}
} // namespace

HfsVolume parse_hfsplus_header(const uint8_t* vh, size_t len) {
    require(len >= 512, "HFS+ header too small");
    uint16_t sig = be16(vh), ver = be16(vh + 2);
    require(sig == 0x482B || sig == 0x4858, "not an HFS+ volume header");
    require(ver == 4 || ver == 5, "HFS+ version unsupported");
    HfsVolume v;
    v.hfsx = sig == 0x4858;
    v.journaled = (be32(vh + 4) & 0x2000) != 0;
    v.file_count = be32(vh + 0x20);
    v.folder_count = be32(vh + 0x24);
    v.block_size = be32(vh + 0x28);
    v.total_blocks = be32(vh + 0x2C);
    require(v.block_size >= 512 && v.block_size <= (1u << 20) && is_power_of_two(v.block_size), "HFS+ block size invalid");
    require(v.total_blocks > 0, "HFS+ block count invalid");
    return v;
}

namespace {

class HfsScanner {
public:
    HfsScanner(BlockDevice& d, const ProgressFn& p) : dev_(d), progress_(p) {}

    FsScanResult run() {
        FsScanResult res;
        res.kind = FsKind::HFSPlus;
        auto vh = read_bytes(dev_, 1024, 512);
        try {
            v_ = parse_hfsplus_header(vh.data(), vh.size());
        } catch (const ParseError&) {
            // Alternate volume header: 1024 bytes before the end of the volume.
            require(dev_.size() >= 2048, "not an HFS+ volume");
            vh = read_bytes(dev_, dev_.size() - 1024, 512);
            v_ = parse_hfsplus_header(vh.data(), vh.size());
            res.warnings.push_back("primary HFS+ volume header damaged; using the alternate header");
        }
        res.cluster_size = v_.block_size;
        res.total_clusters = v_.total_blocks;
        alloc_ = parse_fork(vh.data() + 0x70);
        Fork extf = parse_fork(vh.data() + 0xC0);
        cat_ = parse_fork(vh.data() + 0x110);
        if (v_.journaled) res.warnings.push_back("journaled volume: older catalog copies in the journal are not analysed");
        load_overflow(extf, res);
        cat_ext_ = fork_extents(4, cat_, 0);
        load_catalog(res);
        build(res);
        return res;
    }

private:
    // ------------------------------------------------------------------ forks
    // File-relative extents of a fork, completed from the extents overflow file.
    std::vector<HfsExt> fork_extents(uint32_t file_id, const Fork& f, uint8_t fork_type) {
        std::vector<HfsExt> out;
        uint64_t blocks = 0;
        for (auto& e : f.ext) {
            if (!e.count) break;
            out.push_back(e);
            blocks += e.count;
        }
        auto it = overflow_.find((uint64_t(file_id) << 8) | fork_type);
        if (it != overflow_.end())
            for (auto& kv : it->second) {
                if (kv.first != blocks) continue; // overflow records continue exactly where the previous extents end
                for (auto& e : kv.second) { if (!e.count) break; out.push_back(e); blocks += e.count; }
            }
        return out;
    }

    // Reads `len` bytes at fork-relative `off` through the fork's extents.
    bool read_fork(const std::vector<HfsExt>& ex, uint64_t off, uint8_t* out, size_t len) {
        uint64_t pos = 0;
        size_t done = 0;
        for (auto& e : ex) {
            uint64_t elen = uint64_t(e.count) * v_.block_size;
            if (done < len && off + done < pos + elen && off + done >= pos) {
                uint64_t in = off + done - pos;
                size_t n = size_t(std::min<uint64_t>(elen - in, len - done));
                uint64_t dev_off = uint64_t(e.start) * v_.block_size + in;
                IoResult r = dev_.read_at(dev_off, out + done, n);
                if (r.status == IoStatus::DeviceGone) throw IoError(r.status, dev_off, r.os_error, "device removed");
                if (r.status != IoStatus::Ok || r.bytes != n) return false;
                done += n;
            }
            pos += elen;
        }
        return done == len;
    }

    struct Tree { uint16_t node_size = 0; uint32_t total_nodes = 0, first_leaf = 0; };

    bool read_header(const std::vector<HfsExt>& ex, Tree& t) {
        uint8_t h[256];
        if (!read_fork(ex, 0, h, 256)) return false;
        if (int8_t(h[8]) != 1) return false; // header node
        t.first_leaf = be32(h + 14 + 10);
        t.node_size = be16(h + 14 + 18);
        t.total_nodes = be32(h + 14 + 22);
        return t.node_size >= 512 && t.node_size <= 32768 && is_power_of_two(t.node_size) && t.total_nodes > 0 &&
               t.total_nodes < (1u << 26);
    }

    // Record offsets of a node; validates ordering and bounds.
    static bool record_offsets(const std::vector<uint8_t>& n, std::vector<uint16_t>& offs) {
        uint16_t count = be16(n.data() + 10);
        size_t ns = n.size();
        if (2u * (count + 1u) + 14u > ns) return false;
        offs.resize(count + 1u);
        for (uint32_t i = 0; i <= count; ++i) offs[i] = be16(n.data() + ns - 2 * (i + 1));
        for (uint32_t i = 0; i <= count; ++i) {
            if (offs[i] < 14 || offs[i] > ns - 2 * (count + 1)) return false;
            if (i && offs[i] < offs[i - 1]) return false;
        }
        return true;
    }

    void load_overflow(const Fork& f, FsScanResult& res) {
        std::vector<HfsExt> ex;
        for (auto& e : f.ext) { if (!e.count) break; ex.push_back(e); }
        Tree t;
        if (ex.empty() || !read_header(ex, t)) return;
        std::vector<uint8_t> n(t.node_size);
        std::vector<uint16_t> offs;
        std::unordered_set<uint32_t> seen;
        for (uint32_t node = t.first_leaf; node && node < t.total_nodes && seen.insert(node).second;) {
            if (!read_fork(ex, uint64_t(node) * t.node_size, n.data(), n.size())) { res.warnings.push_back("extents overflow node unreadable"); break; }
            if (int8_t(n[8]) != -1 || !record_offsets(n, offs)) break;
            for (size_t i = 0; i + 1 < offs.size(); ++i) {
                const uint8_t* r = n.data() + offs[i];
                if (offs[i] + 12u + 64u > offs[i + 1]) continue;
                if (be16(r) != 10) continue;
                uint8_t fork_type = r[2];
                uint32_t fid = be32(r + 4), start = be32(r + 8);
                std::vector<HfsExt> recs;
                for (int k = 0; k < 8; ++k) recs.push_back({be32(r + 12 + 8 * k), be32(r + 16 + 8 * k)});
                overflow_[(uint64_t(fid) << 8) | fork_type].emplace_back(start, recs);
            }
            node = be32(n.data());
        }
        for (auto& kv : overflow_)
            std::sort(kv.second.begin(), kv.second.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    }

    // ------------------------------------------------------------------ catalog
    struct Item {
        uint32_t cnid = 0, parent = 0;
        std::string name;
        bool folder = false, has_record = false, deleted = false, compressed = false;
        Fork data;
        int64_t created = 0, modified = 0;
    };

    // Parses one catalog leaf record at `p` (up to `avail` bytes). Returns its length or 0.
    size_t parse_record(const uint8_t* p, size_t avail, bool deleted) {
        if (avail < 8) return 0;
        uint16_t kl = be16(p);
        if (kl < 6 || kl > 516 || kl % 2) return 0;
        uint32_t parent = be32(p + 2);
        uint16_t nlen = be16(p + 6);
        if (nlen > 255 || 6u + 2u * nlen != kl || 2u + kl + 2u > avail) return 0;
        const uint8_t* body = p + 2 + kl;
        size_t left = avail - 2 - kl;
        uint16_t type = be16(body);
        std::string name = utf16be(p + 8, nlen);
        if (type == 1 || type == 2) {
            size_t need = type == 1 ? 88 : 248;
            if (left < need || nlen == 0) return 0;
            Item it;
            it.cnid = be32(body + 8);
            if (it.cnid < 2) return 0;
            it.parent = parent;
            it.name = name;
            it.folder = type == 1;
            it.has_record = true;
            it.deleted = deleted;
            it.created = hfs_time(be32(body + 12));
            it.modified = hfs_time(be32(body + 16));
            if (type == 2) {
                it.compressed = (body[0x29] & 0x20) != 0; // UF_COMPRESSED (decmpfs)
                it.data = parse_fork(body + 88);
                if (it.data.size > uint64_t(v_.total_blocks) * v_.block_size) return 0;
            }
            add(it);
            return 2 + kl + need;
        }
        if (type == 3 || type == 4) {
            if (left < 10 || parent < 2 || nlen != 0) return 0;
            uint32_t tparent = be32(body + 4);
            uint16_t tlen = be16(body + 8);
            if (tlen == 0 || tlen > 255 || left < 10u + 2u * tlen) return 0;
            Item it;
            it.cnid = parent;
            it.parent = tparent;
            it.name = utf16be(body + 10, tlen);
            it.folder = type == 3;
            it.deleted = deleted;
            add(it);
            return 2 + kl + 10 + 2 * tlen;
        }
        return 0;
    }

    void add(const Item& it) {
        auto& slot = items_[it.cnid];
        if (!it.deleted) live_.insert(it.cnid);
        // A full record beats a thread; a live record beats a deleted one.
        bool better = slot.cnid == 0 || (!it.deleted && slot.deleted) || (it.has_record && !slot.has_record && it.deleted == slot.deleted);
        if (better) slot = it;
        else if (slot.name.empty() && !it.name.empty()) { slot.name = it.name; slot.parent = it.parent; }
    }

    void load_catalog(FsScanResult& res) {
        Tree t;
        require(read_header(cat_ext_, t), "HFS+ catalog header unreadable (use Deep Scan)");
        std::vector<uint8_t> n(t.node_size);
        std::vector<uint16_t> offs;
        std::unordered_set<uint32_t> chain;
        uint64_t done = 0;
        // 1. Live leaf records along the leaf chain.
        for (uint32_t node = t.first_leaf; node && node < t.total_nodes && chain.insert(node).second;) {
            if (progress_ && !progress_(done++, t.total_nodes)) { res.cancelled = true; return; }
            if (!read_fork(cat_ext_, uint64_t(node) * t.node_size, n.data(), n.size())) { res.warnings.push_back("catalog node " + std::to_string(node) + " unreadable"); break; }
            if (int8_t(n[8]) != -1 || !record_offsets(n, offs)) { res.warnings.push_back("catalog leaf chain damaged at node " + std::to_string(node)); break; }
            for (size_t i = 0; i + 1 < offs.size(); ++i) parse_record(n.data() + offs[i], offs[i + 1] - offs[i], false);
            scan_slack(n, offs.back(), n.size() - 2 * offs.size());
            node = be32(n.data());
        }
        // 2. Other nodes that still look like leaves (released but not erased by
        //    non-Apple implementations, or cut off from a damaged chain).
        for (uint32_t node = 1; node < t.total_nodes && node < (1u << 20); ++node) {
            if (chain.count(node)) continue;
            if (progress_ && !progress_(done++, t.total_nodes)) { res.cancelled = true; return; }
            if (!read_fork(cat_ext_, uint64_t(node) * t.node_size, n.data(), n.size())) continue;
            if (int8_t(n[8]) != -1 || n[9] != 1) continue;
            if (record_offsets(n, offs)) {
                for (size_t i = 0; i + 1 < offs.size(); ++i) parse_record(n.data() + offs[i], offs[i + 1] - offs[i], true);
                scan_slack(n, offs.back(), n.size() - 2 * offs.size());
            } else {
                scan_slack(n, 14, n.size());
            }
        }
    }

    // Deleted records in a node's free space: try every even offset.
    void scan_slack(const std::vector<uint8_t>& n, size_t from, size_t to) {
        for (size_t p = (from + 1) & ~size_t(1); p + 8 < to;) {
            size_t used = parse_record(n.data() + p, to - p, true);
            p += used ? used : 2;
        }
    }

    // ------------------------------------------------------------------ output
    std::string path_of(uint32_t cnid, bool& orphan) {
        std::vector<std::string> parts;
        orphan = false;
        uint32_t cur = cnid;
        for (int depth = 0; depth < 256; ++depth) {
            if (cur == 2) break; // root folder
            auto it = items_.find(cur);
            if (it == items_.end() || it->second.name.empty()) { orphan = true; break; }
            parts.push_back(sanitize_file_name(it->second.name));
            if (it->second.parent == cur) { orphan = true; break; }
            cur = it->second.parent;
        }
        std::string p = orphan ? "\\$Orphans" : "";
        for (auto i = parts.rbegin(); i != parts.rend(); ++i) p += "\\" + *i;
        return p;
    }

    bool block_used(uint32_t b) {
        if (bitmap_.empty()) {
            uint64_t bytes = std::min<uint64_t>(alloc_.size, (uint64_t(v_.total_blocks) + 7) / 8);
            if (bytes > (512ull << 20)) return false;
            bitmap_.assign(size_t(bytes), 0);
            std::vector<HfsExt> ex;
            for (auto& e : alloc_.ext) { if (!e.count) break; ex.push_back(e); }
            auto more = fork_extents(6, alloc_, 0);
            if (more.size() > ex.size()) ex = more;
            if (!read_fork(ex, 0, bitmap_.data(), bitmap_.size())) bitmap_.clear();
            if (bitmap_.empty()) bitmap_.assign(1, 0);
        }
        if (b / 8 >= bitmap_.size()) return false;
        return (bitmap_[b / 8] >> (7 - b % 8)) & 1;
    }

    void build(FsScanResult& res) {
        for (auto& kv : items_) {
            const Item& it = kv.second;
            if (it.cnid < 16 && it.cnid != 2) continue; // reserved metadata CNIDs
            if (it.cnid == 2) { res.label = it.name; continue; }
            if (it.name.empty()) continue;
            if (it.name.find("HFS+ Private Data") != std::string::npos || it.name == ".journal" || it.name == ".journal_info_block") continue;
            FsEntry e;
            e.id = it.cnid;
            e.parent_id = it.parent;
            e.name = sanitize_file_name(it.name);
            e.is_dir = it.folder;
            e.deleted = it.deleted && !live_.count(it.cnid);
            e.created = it.created;
            e.modified = it.modified;
            e.path = path_of(it.cnid, e.orphan);
            if (!e.is_dir) {
                if (!it.has_record) {
                    e.size_unknown = true;
                    e.note = "only the name survives (catalog thread record); the record with the data location was overwritten";
                } else {
                    e.size = it.data.size;
                    if (it.compressed) { e.compressed = true; e.note = "HFS+ compressed file (decmpfs): data is stored in an extended attribute / resource fork, not supported"; }
                    auto ex = fork_extents(it.cnid, it.data, 0);
                    uint64_t have = 0, conflict = 0, total = 0;
                    for (auto& x : ex) {
                        if (uint64_t(x.start) + x.count > v_.total_blocks) { e.note = "fork extent outside the volume"; ex.clear(); have = 0; break; }
                        e.extents.push_back({uint64_t(x.start) * v_.block_size, uint64_t(x.count) * v_.block_size, false});
                        have += uint64_t(x.count) * v_.block_size;
                        if (e.deleted)
                            for (uint32_t b = x.start; b < x.start + x.count && total < 1000000; ++b) { ++total; if (block_used(b)) ++conflict; }
                    }
                    if (have < e.size && !e.compressed) e.note = "data extents cover less than the file size (extents overflow records missing)";
                    if (conflict) {
                        e.alloc_conflict = true;
                        e.note = std::to_string(conflict) + " of " + std::to_string(total) + " blocks are now used by other files (likely overwritten)";
                    }
                    if (e.deleted && e.note.empty()) e.note = "deleted catalog record recovered from B-tree node free space";
                }
            } else if (e.deleted) {
                continue; // a deleted folder adds nothing by itself; its files carry its path
            }
            res.entries.push_back(std::move(e));
        }
        std::sort(res.entries.begin(), res.entries.end(), [](const FsEntry& a, const FsEntry& b) { return a.path < b.path; });
        if (progress_) progress_(1, 1);
    }

    BlockDevice& dev_;
    const ProgressFn& progress_;
    HfsVolume v_;
    Fork alloc_, cat_;
    std::vector<HfsExt> cat_ext_;
    std::unordered_map<uint64_t, std::vector<std::pair<uint32_t, std::vector<HfsExt>>>> overflow_;
    std::map<uint32_t, Item> items_;
    std::unordered_set<uint32_t> live_;
    std::vector<uint8_t> bitmap_;
};

} // namespace

FsScanResult scan_hfsplus(BlockDevice& volume, const ProgressFn& progress) {
    HfsScanner s(volume, progress);
    return s.run();
}

} // namespace arsh
