#include "ext4.hpp"
#include "../common/bytes.hpp"
#include <algorithm>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace arsh {

namespace {
constexpr uint32_t INCOMPAT_FILETYPE = 0x2, INCOMPAT_EXTENTS = 0x40, INCOMPAT_64BIT = 0x80, INCOMPAT_META_BG = 0x10,
                   INCOMPAT_INLINE = 0x8000, INCOMPAT_ENCRYPT = 0x10000;
constexpr uint32_t COMPAT_HAS_JOURNAL = 0x4;
constexpr uint32_t FL_EXTENTS = 0x80000, FL_INLINE = 0x10000000, FL_ENCRYPT = 0x800;
// Not S_IFMT etc.: MSVC defines those names as macros.
constexpr uint16_t EXT_IFMT = 0xF000, EXT_IFDIR = 0x4000, EXT_IFREG = 0x8000, EXT_IFLNK = 0xA000;
constexpr uint32_t ROOT_INO = 2;

uint32_t be32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
} // namespace

Ext4Super parse_ext4_super(const uint8_t* p, size_t len) {
    ByteView v(p, len);
    require(len >= 1024 && v.u16le(0x38) == 0xEF53, "ext superblock magic missing");
    Ext4Super s;
    uint32_t log = v.u32le(0x18);
    require(log <= 6, "ext block size invalid");
    s.block_size = 1024u << log;
    s.inodes_count = v.u32le(0x00);
    s.first_data_block = v.u32le(0x14);
    s.blocks_per_group = v.u32le(0x20);
    s.inodes_per_group = v.u32le(0x28);
    s.compat = v.u32le(0x5C);
    s.incompat = v.u32le(0x60);
    s.ro_compat = v.u32le(0x64);
    uint32_t rev = v.u32le(0x4C);
    s.inode_size = rev >= 1 ? v.u16le(0x58) : 128;
    s.blocks = v.u32le(0x04);
    if (s.incompat & INCOMPAT_64BIT) {
        s.blocks |= uint64_t(v.u32le(0x150)) << 32;
        s.desc_size = v.u16le(0xFE);
        require(s.desc_size >= 64 && s.desc_size <= 1024 && is_power_of_two(s.desc_size), "ext descriptor size invalid");
    }
    s.journal_inode = (s.compat & COMPAT_HAS_JOURNAL) ? v.u32le(0xE0) : 0;
    require(s.blocks_per_group >= 8 && s.blocks_per_group <= s.block_size * 8, "ext blocks per group invalid");
    require(s.inodes_per_group >= 1 && s.inodes_per_group <= s.block_size * 8, "ext inodes per group invalid");
    require(s.inode_size >= 128 && s.inode_size <= s.block_size && is_power_of_two(s.inode_size), "ext inode size invalid");
    require(s.blocks > s.first_data_block, "ext block count invalid");
    require(s.first_data_block == (s.block_size == 1024 ? 1u : 0u), "ext first data block invalid");
    std::string l(reinterpret_cast<const char*>(p + 0x78), 16);
    l = l.substr(0, l.find('\0'));
    s.label = l;
    return s;
}

namespace {

struct Inode {
    bool ok = false;
    uint16_t mode = 0, links = 0;
    uint64_t size = 0;
    uint32_t flags = 0, dtime = 0, generation = 0;
    int64_t mtime = 0, ctime = 0, crtime = 0;
    uint8_t iblock[60] = {};
    bool is_dir() const { return (mode & EXT_IFMT) == EXT_IFDIR; }
    bool is_reg() const { return (mode & EXT_IFMT) == EXT_IFREG; }
};

Inode parse_inode(const uint8_t* p, uint32_t isize) {
    Inode n;
    ByteView v(p, isize);
    n.mode = v.u16le(0);
    n.size = uint64_t(v.u32le(4)) | (uint64_t(v.u32le(0x6C)) << 32);
    n.ctime = v.u32le(0x0C);
    n.mtime = v.u32le(0x10);
    n.dtime = v.u32le(0x14);
    n.links = v.u16le(0x1A);
    n.flags = v.u32le(0x20);
    n.generation = v.u32le(0x64);
    std::memcpy(n.iblock, p + 0x28, 60);
    if (isize > 128) {
        uint16_t extra = v.u16le(0x80);
        if (extra >= 0x18 && 0x90 + 4 <= isize) n.crtime = v.u32le(0x90);
    }
    n.ok = true;
    return n;
}

struct JCopy { uint64_t journal_block; uint32_t sequence; bool escaped; };

class Ext4Scanner {
public:
    Ext4Scanner(BlockDevice& d, const ProgressFn& p) : dev_(d), progress_(p) {}

    FsScanResult run() {
        FsScanResult res;
        res.kind = FsKind::Ext4;
        auto sb = read_bytes(dev_, 1024, 1024);
        s_ = parse_ext4_super(sb.data(), sb.size());
        res.cluster_size = s_.block_size;
        res.total_clusters = s_.blocks;
        res.label = s_.label;
        if (s_.incompat & INCOMPAT_META_BG) res.warnings.push_back("meta_bg layout: group descriptors outside the first group are not read");
        if (checked_mul(s_.blocks, s_.block_size) > dev_.size())
            res.warnings.push_back("volume is larger than the readable device (truncated image or partition)");
        load_groups(res);
        load_journal(res);
        walk(res);
        recover_orphans(res);
        return res;
    }

private:
    // ------------------------------------------------------------------ layout
    void load_groups(FsScanResult& res) {
        uint64_t groups = s_.groups();
        require(groups > 0 && groups < (1ull << 32), "ext group count invalid");
        uint64_t gdt = uint64_t(s_.first_data_block + 1) * s_.block_size;
        uint64_t bytes = checked_mul(groups, s_.desc_size);
        require(bytes <= (256ull << 20), "ext group descriptor table too large");
        auto d = read_bytes(dev_, gdt, size_t(bytes));
        itable_.resize(size_t(groups));
        bbitmap_.resize(size_t(groups));
        for (uint64_t g = 0; g < groups; ++g) {
            ByteView v(d.data() + g * s_.desc_size, s_.desc_size);
            uint64_t bb = v.u32le(0x00), it = v.u32le(0x08);
            if (s_.desc_size >= 64) { bb |= uint64_t(v.u32le(0x20)) << 32; it |= uint64_t(v.u32le(0x28)) << 32; }
            itable_[size_t(g)] = it;
            bbitmap_[size_t(g)] = bb;
            if (it >= s_.blocks) { itable_[size_t(g)] = 0; res.warnings.push_back("group " + std::to_string(g) + ": inode table outside volume"); }
        }
    }

    uint64_t inode_location(uint32_t ino, uint64_t* block = nullptr, uint32_t* off_in_block = nullptr) const {
        if (ino == 0 || ino > s_.inodes_count) return 0;
        uint64_t g = (ino - 1) / s_.inodes_per_group, idx = (ino - 1) % s_.inodes_per_group;
        if (g >= itable_.size() || itable_[size_t(g)] == 0) return 0;
        uint64_t byte = idx * s_.inode_size;
        uint64_t blk = itable_[size_t(g)] + byte / s_.block_size;
        if (block) *block = blk;
        if (off_in_block) *off_in_block = uint32_t(byte % s_.block_size);
        return blk * s_.block_size + byte % s_.block_size;
    }

    Inode read_inode(uint32_t ino) {
        uint64_t off = inode_location(ino);
        if (!off) return {};
        std::vector<uint8_t> buf(s_.inode_size);
        IoResult r = dev_.read_at(off, buf.data(), buf.size());
        if (r.status == IoStatus::DeviceGone) throw IoError(r.status, off, r.os_error, "device removed");
        if (r.status != IoStatus::Ok || r.bytes != buf.size()) return {};
        return parse_inode(buf.data(), s_.inode_size);
    }

    bool block_in_use(uint64_t blk) {
        uint64_t rel = blk - s_.first_data_block;
        uint64_t g = rel / s_.blocks_per_group, bit = rel % s_.blocks_per_group;
        if (blk < s_.first_data_block || g >= bbitmap_.size() || bbitmap_[size_t(g)] == 0) return false;
        auto& cache = bitmap_cache_[g];
        if (cache.empty()) {
            cache.assign(s_.block_size, 0);
            IoResult r = dev_.read_at(bbitmap_[size_t(g)] * s_.block_size, cache.data(), cache.size());
            if (r.status != IoStatus::Ok) { cache.assign(s_.block_size, 0); }
        }
        return (cache[size_t(bit / 8)] >> (bit % 8)) & 1;
    }

    // ------------------------------------------------------------------ block mapping
    struct Run { uint64_t lblk, pblk, len; bool uninit; };

    bool read_block(uint64_t blk, std::vector<uint8_t>& out) {
        out.resize(s_.block_size);
        if (blk >= s_.blocks) return false;
        IoResult r = dev_.read_at(blk * s_.block_size, out.data(), out.size());
        if (r.status == IoStatus::DeviceGone) throw IoError(r.status, blk * s_.block_size, r.os_error, "device removed");
        return r.status == IoStatus::Ok && r.bytes == out.size();
    }

    // Extent tree: node = 12-byte header + entries. Depth-checked, magic-checked, bounded.
    bool extent_node(const uint8_t* p, size_t len, int depth_left, std::vector<Run>& runs, std::string& err) {
        ByteView v(p, len);
        if (len < 12 || v.u16le(0) != 0xF30A) { err = "extent header damaged"; return false; }
        uint16_t entries = v.u16le(2), max = v.u16le(4), depth = v.u16le(6);
        if (entries > max || 12u + size_t(entries) * 12u > len || depth > 5 || int(depth) > depth_left) { err = "extent header invalid"; return false; }
        for (uint16_t i = 0; i < entries; ++i) {
            const uint8_t* e = p + 12 + size_t(i) * 12;
            ByteView ev(e, 12);
            if (depth == 0) {
                uint32_t lblk = ev.u32le(0);
                uint16_t l = ev.u16le(4);
                uint64_t pblk = (uint64_t(ev.u16le(6)) << 32) | ev.u32le(8);
                bool uninit = l > 32768;
                uint64_t n = uninit ? l - 32768u : l;
                if (n == 0 || pblk + n > s_.blocks) { err = "extent points outside the volume"; return false; }
                runs.push_back({lblk, pblk, n, uninit});
                if (runs.size() > (1u << 20)) { err = "too many extents"; return false; }
            } else {
                uint64_t leaf = (uint64_t(ev.u16le(8)) << 32) | ev.u32le(4);
                std::vector<uint8_t> blk;
                if (!read_block(leaf, blk)) { err = "extent index block unreadable"; return false; }
                if (!extent_node(blk.data(), blk.size(), int(depth) - 1, runs, err)) return false;
            }
        }
        return true;
    }

    // Classic ext2/3 block map: 12 direct, single/double/triple indirect.
    void blockmap(const uint8_t* ib, uint64_t nblocks, std::vector<Run>& runs) {
        uint64_t l = 0;
        auto add = [&](uint64_t p) {
            if (p && p < s_.blocks) {
                if (!runs.empty() && !runs.back().uninit && runs.back().lblk + runs.back().len == l && runs.back().pblk + runs.back().len == p) ++runs.back().len;
                else runs.push_back({l, p, 1, false});
            }
            ++l;
        };
        ByteView v(ib, 60);
        for (int i = 0; i < 12 && l < nblocks; ++i) add(v.u32le(size_t(i) * 4));
        const uint64_t per = s_.block_size / 4;
        std::function<void(uint64_t, int)> ind = [&](uint64_t blk, int level) {
            if (l >= nblocks) return;
            uint64_t span = 1;
            for (int k = 0; k < level; ++k) span *= per;
            if (blk == 0 || blk >= s_.blocks) { l += span * per; return; }
            std::vector<uint8_t> b;
            if (!read_block(blk, b)) { l += span * per; return; }
            ByteView bv(b);
            for (uint64_t i = 0; i < per && l < nblocks; ++i) {
                uint32_t p = bv.u32le(size_t(i) * 4);
                if (level == 0) add(p);
                else ind(p, level - 1);
            }
        };
        ind(v.u32le(48), 0);
        ind(v.u32le(52), 1);
        ind(v.u32le(56), 2);
    }

    // Builds byte extents for an inode's data. Holes and unwritten extents are sparse (read as zeros).
    bool map(const Inode& n, std::vector<Extent>& out, std::string& err) {
        std::vector<Run> runs;
        uint64_t nblocks = div_round_up(n.size, s_.block_size);
        if (n.flags & FL_EXTENTS) {
            if (!extent_node(n.iblock, 60, 5, runs, err)) return false;
        } else {
            blockmap(n.iblock, nblocks, runs);
        }
        std::sort(runs.begin(), runs.end(), [](const Run& a, const Run& b) { return a.lblk < b.lblk; });
        uint64_t l = 0;
        for (auto& r : runs) {
            if (r.lblk >= nblocks) break;
            if (r.lblk < l) { err = "overlapping extents"; return false; }
            if (r.lblk > l) out.push_back({0, (r.lblk - l) * s_.block_size, true});
            uint64_t len = std::min(r.len, nblocks - r.lblk);
            out.push_back({r.uninit ? 0 : r.pblk * s_.block_size, len * s_.block_size, r.uninit});
            l = r.lblk + len;
        }
        if (l < nblocks) out.push_back({0, (nblocks - l) * s_.block_size, true}); // trailing hole
        return true;
    }

    // ------------------------------------------------------------------ journal (jbd2)
    void load_journal(FsScanResult& res) {
        if (!s_.journal_inode) return;
        Inode j = read_inode(s_.journal_inode);
        std::vector<Extent> ex;
        std::string err;
        if (!j.ok || !map(j, ex, err)) { res.warnings.push_back("journal unreadable: deleted-file block lists cannot be rebuilt"); return; }
        jext_ = ex;
        std::vector<uint8_t> b(s_.block_size);
        if (!jread(0, b)) return;
        if (be32(b.data()) != 0xC03B3998u) { res.warnings.push_back("journal superblock missing"); return; }
        uint32_t type = be32(b.data() + 4);
        if (type != 3 && type != 4) return;
        uint32_t jbs = be32(b.data() + 0x0C), maxlen = be32(b.data() + 0x10), first = be32(b.data() + 0x14);
        if (jbs != s_.block_size || maxlen < 2) { res.warnings.push_back("journal geometry unsupported"); return; }
        uint32_t incompat = type == 4 ? be32(b.data() + 0x28) : 0;
        bool b64 = incompat & 0x2, csum2 = incompat & 0x8, csum3 = incompat & 0x10;
        size_t tag = csum3 ? 16 : (8 + (b64 ? 4 : 0));
        uint64_t total = std::min<uint64_t>(maxlen, jblocks());
        // Old transactions stay in the journal until overwritten; scan all of it.
        for (uint64_t jb = std::max<uint32_t>(first, 1); jb < total; ++jb) {
            if (!jread(jb, b) || be32(b.data()) != 0xC03B3998u || be32(b.data() + 4) != 1) continue;
            uint32_t seq = be32(b.data() + 8);
            size_t off = 12, end = s_.block_size - ((csum2 || csum3) ? 4 : 0);
            uint64_t data = jb + 1;
            for (int guard = 0; off + tag <= end && guard < 4096; ++guard) {
                const uint8_t* t = b.data() + off;
                uint64_t fsblk = be32(t);
                uint32_t flags = csum3 ? be32(t + 4) : uint32_t((t[6] << 8) | t[7]);
                if (csum3 && b64) fsblk |= uint64_t(be32(t + 8)) << 32;
                else if (!csum3 && b64) fsblk |= uint64_t(be32(t + 8)) << 32;
                if (data >= total) data = first ? first : 1; // circular log
                if (fsblk < s_.blocks) jcopies_[fsblk].push_back({data, seq, (flags & 0x1) != 0});
                ++data;
                off += tag;
                if (!(flags & 0x2)) off += 16; // UUID follows unless SAME_UUID
                if (flags & 0x8) break;        // last tag
            }
        }
    }

    uint64_t jblocks() const { uint64_t n = 0; for (auto& e : jext_) n += e.length; return n / s_.block_size; }

    bool jread(uint64_t jb, std::vector<uint8_t>& out) {
        out.resize(s_.block_size);
        uint64_t byte = jb * s_.block_size;
        for (auto& e : jext_) {
            if (byte < e.length) {
                if (e.sparse) return false;
                IoResult r = dev_.read_at(e.offset + byte, out.data(), out.size());
                if (r.status == IoStatus::DeviceGone) throw IoError(r.status, e.offset + byte, r.os_error, "device removed");
                return r.status == IoStatus::Ok && r.bytes == out.size();
            }
            byte -= e.length;
        }
        return false;
    }

    // Newest journal copy of inode `ino` that still describes a live file with data.
    bool journal_inode(uint32_t ino, uint32_t generation, Inode& out, uint32_t& seq_out) {
        uint64_t blk; uint32_t off;
        if (!inode_location(ino, &blk, &off)) return false;
        auto it = jcopies_.find(blk);
        if (it == jcopies_.end()) return false;
        auto copies = it->second;
        std::sort(copies.begin(), copies.end(), [](const JCopy& a, const JCopy& b) { return int32_t(a.sequence - b.sequence) > 0; });
        std::vector<uint8_t> b;
        for (auto& c : copies) {
            if (!jread(c.journal_block, b)) continue;
            if (c.escaped) { b[0] = 0xC0; b[1] = 0x3B; b[2] = 0x39; b[3] = 0x98; }
            Inode n = parse_inode(b.data() + off, s_.inode_size);
            if (n.links == 0 || n.dtime != 0 || (n.mode & EXT_IFMT) == 0) continue;
            if (generation && n.generation != generation) continue; // a different file that used this inode earlier
            if (n.size == 0 && !n.is_dir()) continue;
            out = n;
            seq_out = c.sequence;
            return true;
        }
        return false;
    }

    // ------------------------------------------------------------------ directories
    struct Dirent { uint32_t ino; std::string name; uint8_t type; bool deleted; bool from_journal = false; };

    static bool plausible_name(const uint8_t* p, size_t n) {
        if (n == 0) return false;
        for (size_t i = 0; i < n; ++i) if (p[i] == 0 || p[i] == '/') return false;
        return true;
    }

    std::vector<Dirent> parse_dir_block(const uint8_t* b, size_t bs) {
        std::vector<Dirent> out;
        bool ft = s_.incompat & INCOMPAT_FILETYPE;
        size_t off = 0;
        while (off + 8 <= bs) {
            ByteView v(b + off, bs - off);
            uint32_t ino = v.u32le(0);
            uint16_t rec = v.u16le(4);
            uint8_t nl = b[off + 6];
            uint8_t type = ft ? b[off + 7] : 0;
            if (rec < 8 || rec % 4 || off + rec > bs) break;
            size_t used = (8u + nl + 3u) & ~3u;
            bool tail = ino == 0 && rec == 12 && nl == 0 && b[off + 7] == 0xDE; // checksum tail
            if (!tail && nl && 8u + nl <= rec && plausible_name(b + off + 8, nl)) {
                std::string name(reinterpret_cast<const char*>(b + off + 8), nl);
                // inode 0 = the first entry of a block was deleted; its name stays.
                if (name != "." && name != "..") out.push_back({ino, name, type, ino == 0});
            }
            // Deleted entries hide in the slack after this entry's real length.
            size_t s = off + (nl ? used : 8);
            while (s + 8 <= off + rec) {
                ByteView sv(b + s, off + rec - s);
                uint32_t dino = sv.u32le(0);
                uint16_t drec = sv.u16le(4);
                uint8_t dnl = b[s + 6];
                size_t dused = (8u + dnl + 3u) & ~3u;
                if (dino && dino <= s_.inodes_count && dnl && drec >= dused && drec % 4 == 0 && s + dused <= off + rec &&
                    plausible_name(b + s + 8, dnl)) {
                    std::string name(reinterpret_cast<const char*>(b + s + 8), dnl);
                    if (name != "." && name != "..") out.push_back({dino, name, ft ? b[s + 7] : uint8_t(0), true});
                    s += dused;
                } else {
                    s += 4;
                }
            }
            off += rec;
        }
        return out;
    }

    // Directory entries from the directory's current blocks plus, when the
    // journal holds older copies of those blocks, the entries they contained
    // (modern kernels wipe a deleted entry's name; the journal copy keeps it).
    std::vector<Dirent> read_dir_with_history(const std::vector<Extent>& ex, uint64_t size) {
        auto all = read_dir(ex, size);
        std::vector<uint8_t> b;
        uint64_t done = 0;
        for (auto& e : ex) {
            for (uint64_t o = 0; o < e.length && done < size && done < (64ull << 20); o += s_.block_size, done += s_.block_size) {
                if (e.sparse) continue;
                auto it = jcopies_.find((e.offset + o) / s_.block_size);
                if (it == jcopies_.end()) continue;
                for (auto& c : it->second) {
                    if (!jread(c.journal_block, b)) continue;
                    if (c.escaped) { b[0] = 0xC0; b[1] = 0x3B; b[2] = 0x39; b[3] = 0x98; }
                    for (auto& d : parse_dir_block(b.data(), b.size())) {
                        if (!d.ino) continue;
                        d.deleted = true; // resolved against the live tree later
                        d.from_journal = true;
                        all.push_back(d);
                    }
                }
            }
        }
        return all;
    }

    std::vector<Dirent> read_dir(const std::vector<Extent>& ex, uint64_t size) {
        std::vector<Dirent> all;
        uint64_t done = 0;
        std::vector<uint8_t> b(s_.block_size);
        for (auto& e : ex) {
            for (uint64_t o = 0; o < e.length && done < size && done < (64ull << 20); o += s_.block_size, done += s_.block_size) {
                if (e.sparse) continue;
                IoResult r = dev_.read_at(e.offset + o, b.data(), b.size());
                if (r.status == IoStatus::DeviceGone) throw IoError(r.status, e.offset + o, r.os_error, "device removed");
                if (r.status != IoStatus::Ok) continue;
                auto d = parse_dir_block(b.data(), b.size());
                all.insert(all.end(), d.begin(), d.end());
            }
        }
        return all;
    }

    // ------------------------------------------------------------------ walk
    struct Pending { uint32_t ino; std::string path; bool deleted; int depth; };

    void fill_entry(FsEntry& e, const Inode& n, bool deleted) {
        e.is_dir = n.is_dir();
        e.deleted = deleted;
        e.modified = n.mtime;
        e.created = n.crtime ? n.crtime : n.ctime;
        if (e.is_dir) return;
        e.size = n.size;
        if (n.flags & FL_ENCRYPT || (s_.incompat & INCOMPAT_ENCRYPT && n.flags & FL_ENCRYPT)) {
            e.encrypted = true;
            e.note = "ext4 encrypted file (fscrypt): contents cannot be decrypted";
            return;
        }
        if (n.flags & FL_INLINE) {
            e.resident = true;
            size_t k = size_t(std::min<uint64_t>(n.size, 60));
            e.resident_data.assign(n.iblock, n.iblock + k);
            if (n.size > 60) { e.size = k; e.note = "inline data: only the first 60 bytes are stored in the inode"; }
            return;
        }
        if ((n.mode & EXT_IFMT) == EXT_IFLNK && n.size < 60 && !(n.flags & FL_EXTENTS)) {
            e.resident = true;
            e.resident_data.assign(n.iblock, n.iblock + n.size);
            return;
        }
        std::string err;
        if (!map(n, e.extents, err)) { e.extents.clear(); e.note = "block map damaged: " + err; }
        if (deleted) {
            uint64_t conflict = 0, total = 0;
            for (auto& x : e.extents) {
                if (x.sparse) continue;
                for (uint64_t b = x.offset / s_.block_size, end = b + x.length / s_.block_size; b < end && total < 1000000; ++b) {
                    ++total;
                    if (block_in_use(b)) ++conflict;
                }
            }
            if (conflict) {
                e.alloc_conflict = true;
                e.note = std::to_string(conflict) + " of " + std::to_string(total) + " blocks are now used by other files (likely overwritten)";
            }
        }
    }

    void walk(FsScanResult& res) {
        std::deque<Pending> q;
        q.push_back({ROOT_INO, "", false, 0});
        std::unordered_set<uint32_t> seen_dirs{ROOT_INO};
        struct Del { uint32_t ino; std::string path; uint8_t type; int depth; };
        std::vector<Del> deleted;
        uint64_t done = 0;
        while (!q.empty()) {
            if (progress_ && !progress_(done, done + q.size())) { res.cancelled = true; return; }
            Pending d = q.front();
            q.pop_front();
            ++done;
            Inode dn;
            std::vector<Extent> ex;
            if (d.deleted) {
                if (!deleted_inode(d.ino, 0, dn)) continue;
            } else {
                dn = read_inode(d.ino);
            }
            if (!dn.ok || !dn.is_dir()) continue;
            std::string err;
            if (!map(dn, ex, err)) { res.warnings.push_back("directory " + (d.path.empty() ? "\\" : d.path) + ": " + err); continue; }
            for (auto& de : read_dir_with_history(ex, dn.size)) {
                std::string path = d.path + "\\" + sanitize_file_name(de.name);
                if (de.deleted || d.deleted) { deleted.push_back({de.ino, path, de.type, d.depth}); continue; }
                Inode n = read_inode(de.ino);
                if (!n.ok || n.links == 0) { deleted.push_back({de.ino, path, de.type, d.depth}); continue; }
                live_.insert(de.ino);
                if (de.ino == s_.journal_inode || de.ino < 11) { if (!n.is_dir()) continue; }
                FsEntry e;
                e.id = de.ino;
                e.name = sanitize_file_name(de.name);
                e.path = path;
                fill_entry(e, n, false);
                res.entries.push_back(std::move(e));
                if (n.is_dir() && d.depth < 64 && seen_dirs.insert(de.ino).second) q.push_back({de.ino, path, false, d.depth + 1});
            }
        }
        // Deleted names: resolved after the walk so that names of files that were
        // only moved or renamed (inode still live) are not reported as deleted.
        std::set<std::pair<uint32_t, std::string>> done_names;
        for (size_t i = 0; i < deleted.size(); ++i) {
            const Del& d = deleted[i];
            if (d.ino && live_.count(d.ino)) continue;
            if (!done_names.insert({d.ino, d.path}).second) continue;
            // One entry per deleted inode: the first (newest-tree) name wins over older journal names.
            if (d.ino && emitted_.count(d.ino)) continue;
            FsEntry e;
            e.id = d.ino;
            e.name = d.path.substr(d.path.rfind('\\') + 1);
            e.path = d.path;
            e.deleted = true;
            Inode n;
            if (d.ino && deleted_inode(d.ino, 0, n)) {
                fill_entry(e, n, true);
                if (e.note.empty()) e.note = journal_note_;
                else e.note = journal_note_ + "; " + e.note;
                emitted_.insert(d.ino);
                if (n.is_dir() && d.depth < 64 && seen_dirs.insert(d.ino).second) {
                    // Contents of a deleted directory: parse its (still present) data blocks.
                    std::vector<Extent> ex;
                    std::string err;
                    if (map(n, ex, err))
                        for (auto& de : read_dir_with_history(ex, n.size))
                            deleted.push_back({de.ino, d.path + "\\" + sanitize_file_name(de.name), de.type, d.depth + 1});
                }
            } else {
                // Only the name survives (the kernel cleared the block list and size).
                e.is_dir = d.type == 2;
                e.size_unknown = true;
                e.note = d.ino ? "only the name survives: the inode's block list was cleared on deletion and no journal copy was found"
                               : "only the name survives: the directory entry no longer points to an inode";
            }
            if (e.is_dir && e.extents.empty() && !emitted_.count(d.ino)) continue; // a bare deleted folder name adds nothing
            res.entries.push_back(std::move(e));
        }
        if (progress_) progress_(done, done);
    }

    // A deleted inode: current on-disk copy if it still has its block list,
    // otherwise the newest journal copy from when the file existed.
    bool deleted_inode(uint32_t ino, uint32_t, Inode& out) {
        journal_note_.clear();
        Inode cur = read_inode(ino);
        if (!cur.ok) return false;
        // The inode now belongs to another (live) file: the old data cannot be identified.
        if (cur.links > 0 && cur.dtime == 0) return false;
        uint32_t seq = 0;
        Inode j;
        if (journal_inode(ino, cur.generation, j, seq)) {
            out = j;
            journal_note_ = "block list rebuilt from the ext4 journal (transaction " + std::to_string(seq) + ")";
            return true;
        }
        // ext2/ext3 or other drivers may leave the block list in place.
        if (cur.size > 0 && (cur.flags & FL_EXTENTS) && ByteView(cur.iblock, 60).u16le(2) > 0) { out = cur; return true; }
        if (cur.size > 0 && !(cur.flags & FL_EXTENTS) && ByteView(cur.iblock, 60).u32le(0) != 0) { out = cur; return true; }
        return false;
    }

    // Deleted files whose names are gone: inodes found only in journal copies.
    void recover_orphans(FsScanResult& res) {
        std::vector<uint8_t> b;
        uint64_t found = 0;
        for (auto& kv : jcopies_) {
            uint64_t blk = kv.first;
            // Is this block inside an inode table?
            uint64_t g = 0;
            bool in_table = false;
            uint64_t per_table = div_round_up(uint64_t(s_.inodes_per_group) * s_.inode_size, s_.block_size);
            for (; g < itable_.size(); ++g)
                if (itable_[size_t(g)] && blk >= itable_[size_t(g)] && blk < itable_[size_t(g)] + per_table) { in_table = true; break; }
            if (!in_table) continue;
            uint64_t first = g * s_.inodes_per_group + (blk - itable_[size_t(g)]) * (s_.block_size / s_.inode_size) + 1;
            for (uint64_t k = 0; k < s_.block_size / s_.inode_size && found < 100000; ++k) {
                uint32_t ino = uint32_t(first + k);
                if (ino < 12 || live_.count(ino) || emitted_.count(ino)) continue;
                Inode cur = read_inode(ino);
                if (!cur.ok || cur.links != 0 || cur.dtime == 0) continue;
                Inode n;
                uint32_t seq;
                if (!journal_inode(ino, cur.generation, n, seq) || n.is_dir() || !n.is_reg()) continue;
                FsEntry e;
                e.id = ino;
                e.name = "inode_" + std::to_string(ino);
                e.path = "\\$Orphans\\" + e.name;
                e.orphan = true;
                fill_entry(e, n, true);
                e.note = "name lost; block list rebuilt from the ext4 journal (transaction " + std::to_string(seq) + ")" +
                         (e.note.empty() ? "" : "; " + e.note);
                emitted_.insert(ino);
                res.entries.push_back(std::move(e));
                ++found;
            }
        }
    }

    BlockDevice& dev_;
    const ProgressFn& progress_;
    Ext4Super s_;
    std::vector<uint64_t> itable_, bbitmap_;
    std::unordered_map<uint64_t, std::vector<uint8_t>> bitmap_cache_;
    std::vector<Extent> jext_;
    std::unordered_map<uint64_t, std::vector<JCopy>> jcopies_;
    std::unordered_set<uint32_t> live_, emitted_;
    std::string journal_note_;
};

} // namespace

FsScanResult scan_ext4(BlockDevice& volume, const ProgressFn& progress) {
    Ext4Scanner s(volume, progress);
    return s.run();
}

} // namespace arsh
