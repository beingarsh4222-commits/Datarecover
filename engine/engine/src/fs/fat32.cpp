// Independent FAT32 parser: BPB, FAT table, cluster chains, live and deleted
// directory entries (including deleted long file names).
#include "fat32.hpp"
#include "dostime.hpp"
#include "../common/bytes.hpp"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <deque>
#include <set>

namespace arsh {

Fat32Boot parse_fat_boot(const uint8_t* sector, size_t len) {
    ByteView v(sector, len);
    require(len >= 512 && v.u16le(510) == 0xAA55, "FAT boot signature missing");
    Fat32Boot b;
    b.bytes_per_sector = v.u16le(11);
    require(b.bytes_per_sector >= 512 && b.bytes_per_sector <= 4096 && is_power_of_two(b.bytes_per_sector),
            "FAT bytes per sector invalid");
    b.sectors_per_cluster = v.u8(13);
    require(b.sectors_per_cluster && is_power_of_two(b.sectors_per_cluster), "FAT sectors per cluster invalid");
    b.cluster_size = b.bytes_per_sector * b.sectors_per_cluster;
    require(b.cluster_size <= (1u << 21), "FAT cluster too large");
    b.reserved_sectors = v.u16le(14);
    b.num_fats = v.u8(16);
    require(b.reserved_sectors > 0 && b.num_fats >= 1 && b.num_fats <= 4, "FAT reserved/FAT count invalid");
    uint32_t root_entries = v.u16le(17);
    b.total_sectors = v.u16le(19) ? v.u16le(19) : v.u32le(32);
    uint32_t fat16_size = v.u16le(22);
    b.fat_sectors = fat16_size ? fat16_size : v.u32le(36);
    require(b.fat_sectors > 0, "FAT size zero");
    b.fat_offset = uint64_t(b.reserved_sectors) * b.bytes_per_sector;
    uint64_t root_sectors = (uint64_t(root_entries) * 32 + b.bytes_per_sector - 1) / b.bytes_per_sector;
    uint64_t fat_end = checked_add(b.reserved_sectors, checked_mul(b.num_fats, b.fat_sectors));
    uint64_t data_sec = checked_add(fat_end, root_sectors);
    require(data_sec < b.total_sectors, "FAT data region beyond volume");
    b.data_offset = checked_mul(data_sec, b.bytes_per_sector);
    uint64_t clusters = (b.total_sectors - data_sec) / b.sectors_per_cluster;
    // FAT32 is identified by its BPB layout (no fixed root directory, 32-bit
    // FAT size), as the Windows and Linux drivers do; small FAT32 volumes made
    // with mkfs -F 32 exist. FAT12 vs FAT16 is decided by the cluster count.
    if (root_entries == 0 && fat16_size == 0) b.fat_bits = 32;
    else b.fat_bits = clusters < 4085 ? 12 : 16;
    if (b.fat_bits == 32) {
        b.root_cluster = v.u32le(44);
    } else {
        require(root_entries > 0, "FAT12/16 volume without root directory entries");
        b.root_dir_offset = checked_mul(fat_end, b.bytes_per_sector);
        b.root_dir_bytes = root_entries * 32;
    }
    uint64_t fat_capacity = checked_mul(b.fat_sectors, b.bytes_per_sector) * 8 / uint64_t(b.fat_bits);
    require(clusters >= 1 && fat_capacity >= 2, "FAT geometry invalid");
    clusters = std::min<uint64_t>(clusters, fat_capacity - 2);
    require(clusters <= 0x0FFFFFF5, "FAT cluster count too large");
    b.cluster_count = uint32_t(clusters);
    if (b.fat_bits == 32)
        require(b.root_cluster >= 2 && b.root_cluster < b.cluster_count + 2, "FAT32 root cluster invalid");
    size_t lab = b.fat_bits == 32 ? 71 : 43, sig = b.fat_bits == 32 ? 66 : 38;
    if (v.u8(sig) == 0x29) {
        std::string l(reinterpret_cast<const char*>(sector + lab), 11);
        while (!l.empty() && l.back() == ' ') l.pop_back();
        if (l != "NO NAME") b.label = l;
    }
    return b;
}

Fat32Boot parse_fat32_boot(const uint8_t* sector, size_t len) {
    Fat32Boot b = parse_fat_boot(sector, len);
    require(b.fat_bits == 32, "not FAT32 (root entries / FAT16 size set)");
    return b;
}

uint8_t fat_lfn_checksum(const uint8_t n[11]) {
    uint8_t sum = 0;
    for (int i = 0; i < 11; ++i) sum = uint8_t(((sum & 1) << 7) + (sum >> 1) + n[i]);
    return sum;
}

namespace {

constexpr uint32_t FAT_EOC = 0x0FFFFFF8;
constexpr uint32_t FAT_BAD = 0x0FFFFFF7;

class Fat32Scanner {
public:
    Fat32Scanner(BlockDevice& d, const ProgressFn& p) : dev_(d), progress_(p) {}

    FsScanResult run() {
        FsScanResult res;
        auto bs = read_bytes(dev_, 0, 512);
        try {
            b_ = parse_fat_boot(bs.data(), bs.size());
        } catch (const ParseError&) {
            // FAT32 keeps a backup boot sector at sector 6 (FAT12/16 have none).
            auto bk = read_bytes(dev_, 6 * 512, 512);
            b_ = parse_fat32_boot(bk.data(), bk.size());
            res.warnings.push_back("primary FAT32 boot sector damaged; using backup at sector 6");
        }
        res.kind = b_.fat_bits == 32 ? FsKind::FAT32 : b_.fat_bits == 16 ? FsKind::FAT16 : FsKind::FAT12;
        res.cluster_size = b_.cluster_size;
        res.total_clusters = b_.cluster_count;
        res.label = b_.label;
        load_fat(res);
        walk(res);
        return res;
    }

private:
    void load_fat(FsScanResult& res) {
        size_t entries = size_t(b_.cluster_count) + 2;
        fat_.assign(entries, 0);
        size_t bytes = (entries * size_t(b_.fat_bits) + 7) / 8;
        std::vector<uint8_t> buf(bytes);
        bool ok = false;
        for (uint32_t copy = 0; copy < b_.num_fats && !ok; ++copy) {
            uint64_t off = b_.fat_offset + uint64_t(copy) * b_.fat_sectors * b_.bytes_per_sector;
            if (!range_within(off, bytes, dev_.size())) continue;
            IoResult r = dev_.read_at(off, buf.data(), bytes);
            if (r.status == IoStatus::DeviceGone) throw IoError(r.status, off, r.os_error, "device removed");
            if (r.status == IoStatus::Ok && r.bytes == bytes) {
                ok = true;
                if (copy > 0) res.warnings.push_back("FAT #1 unreadable; using FAT #" + std::to_string(copy + 1));
            }
        }
        require(ok, "no readable FAT copy");
        // Entries are normalised to FAT32 values so the chain logic is shared:
        // end-of-chain >= FAT_EOC, bad cluster == FAT_BAD.
        for (size_t i = 0; i < entries; ++i) {
            uint32_t x;
            if (b_.fat_bits == 32) {
                x = (uint32_t(buf[4 * i]) | (uint32_t(buf[4 * i + 1]) << 8) | (uint32_t(buf[4 * i + 2]) << 16) |
                     (uint32_t(buf[4 * i + 3]) << 24)) & 0x0FFFFFFF;
            } else if (b_.fat_bits == 16) {
                x = uint32_t(buf[2 * i]) | (uint32_t(buf[2 * i + 1]) << 8);
                if (x >= 0xFFF8) x = FAT_EOC; else if (x == 0xFFF7) x = FAT_BAD;
            } else {
                size_t o = i + i / 2;
                uint32_t w = uint32_t(buf[o]) | (uint32_t(buf[o + 1]) << 8);
                x = (i & 1) ? (w >> 4) : (w & 0x0FFF);
                if (x >= 0xFF8) x = FAT_EOC; else if (x == 0xFF7) x = FAT_BAD;
            }
            fat_[i] = x;
        }
    }

    bool valid_cluster(uint64_t c) const { return c >= 2 && c < uint64_t(b_.cluster_count) + 2; }
    uint64_t cluster_offset(uint64_t c) const { return b_.data_offset + (c - 2) * b_.cluster_size; }

    // Follows a live FAT chain. Returns false if the chain is broken or loops.
    // Loops are detected with an epoch-stamped visited array (O(1) reset).
    bool chain(uint32_t start, std::vector<uint32_t>& out, size_t max_clusters) {
        out.clear();
        if (mark_.size() != fat_.size()) mark_.assign(fat_.size(), 0);
        if (++epoch_ == 0) { std::fill(mark_.begin(), mark_.end(), 0); epoch_ = 1; }
        uint32_t c = start;
        while (valid_cluster(c)) {
            if (mark_[c] == epoch_) return false; // loop
            mark_[c] = epoch_;
            out.push_back(c);
            if (out.size() > max_clusters) return false;
            uint32_t nx = fat_[c];
            if (nx >= FAT_EOC) return true;
            if (nx == FAT_BAD || nx == 0) return false;
            c = nx;
        }
        return false;
    }

    std::vector<Extent> to_extents(const std::vector<uint32_t>& cl) const {
        std::vector<Extent> ex;
        for (uint32_t c : cl) {
            uint64_t off = cluster_offset(c);
            if (!ex.empty() && ex.back().offset + ex.back().length == off) ex.back().length += b_.cluster_size;
            else ex.push_back({off, b_.cluster_size, false});
        }
        return ex;
    }

    struct Dir { std::vector<Extent> extents; std::string path; bool deleted; int depth; };

    std::vector<uint8_t> read_extents(const std::vector<Extent>& ex, size_t cap) {
        std::vector<uint8_t> out;
        for (auto& e : ex) {
            if (out.size() >= cap) break;
            size_t n = size_t(std::min<uint64_t>(e.length, cap - out.size()));
            size_t o = out.size();
            out.resize(o + n);
            IoResult r = dev_.read_at(e.offset, out.data() + o, n);
            if (r.status == IoStatus::DeviceGone) throw IoError(r.status, e.offset, r.os_error, "device removed");
            if (r.status != IoStatus::Ok) std::memset(out.data() + o, 0, n);
        }
        return out;
    }

    static bool plausible_dir_cluster(const uint8_t* p, size_t n) {
        for (size_t o = 0; o + 32 <= n; o += 32) {
            uint8_t f = p[o], a = p[o + 11];
            if (f == 0) return true;
            if (a == 0x0F) continue;
            if (a & 0xC0) return false;
            if (f != 0xE5 && f < 0x20) return false;
        }
        return true;
    }

    void walk(FsScanResult& res) {
        std::deque<Dir> queue;
        std::vector<uint32_t> cl;
        std::set<uint64_t> seen;
        if (b_.fat_bits == 32) {
            if (!chain(b_.root_cluster, cl, 1u << 20)) res.warnings.push_back("root directory chain is damaged");
            queue.push_back({to_extents(cl), "", false, 0});
            seen.insert(cluster_offset(b_.root_cluster));
        } else {
            // FAT12/16: fixed-size root directory region before the data area.
            queue.push_back({{Extent{b_.root_dir_offset, b_.root_dir_bytes, false}}, "", false, 0});
        }
        uint64_t dirs_done = 0;
        while (!queue.empty()) {
            Dir d = std::move(queue.front());
            queue.pop_front();
            if (progress_ && !progress_(dirs_done, dirs_done + queue.size() + 1)) { res.cancelled = true; return; }
            ++dirs_done;
            auto data = read_extents(d.extents, 64u << 20);
            parse_dir(res, data, d, queue, seen);
        }
        if (progress_) progress_(dirs_done, dirs_done);
    }

    void parse_dir(FsScanResult& res, const std::vector<uint8_t>& data, const Dir& d, std::deque<Dir>& queue,
                   std::set<uint64_t>& seen) {
        std::vector<const uint8_t*> lfn;
        for (size_t o = 0; o + 32 <= data.size(); o += 32) {
            const uint8_t* e = data.data() + o;
            uint8_t first = e[0], attr = e[11];
            if (first == 0x00) break;
            if (attr == 0x0F) { lfn.push_back(e); continue; }
            std::vector<const uint8_t*> my_lfn;
            my_lfn.swap(lfn);
            if (attr & 0x08) continue; // volume label
            bool deleted = first == 0xE5 || d.deleted;
            uint8_t sn[11];
            std::memcpy(sn, e, 11);
            if (sn[0] == 0x05) sn[0] = 0xE5; // KANJI escape
            if ((sn[0] == '.' && (sn[1] == ' ' || sn[1] == '.')) && !(first == 0xE5)) continue;
            if (first == 0xE5 && sn[1] == ' ' && sn[2] == ' ') { /* deleted "." entry is unlikely */ }

            std::string longname = assemble_lfn(my_lfn, sn, first == 0xE5);
            std::string name = longname.empty() ? short_name(sn, first == 0xE5, e[12]) : longname;
            if (name.empty() || name == "." || name == "..") continue;

            FsEntry ent;
            ent.id = (d.extents.empty() ? 0 : d.extents[0].offset) + o;
            ent.name = sanitize_file_name(name);
            if (first == 0xE5 && longname.empty())
                ent.note = "first character of the 8.3 name is lost on FAT deletion (shown as '_')";
            ent.path = d.path + "\\" + ent.name;
            ent.is_dir = attr & 0x10;
            ent.deleted = deleted;
            uint32_t start = uint32_t(e[27]) << 8 | e[26];
            if (b_.fat_bits == 32) start |= (uint32_t(e[21]) << 24 | uint32_t(e[20]) << 16);
            ent.size = ent.is_dir ? 0 : (uint32_t(e[28]) | uint32_t(e[29]) << 8 | uint32_t(e[30]) << 16 | uint32_t(e[31]) << 24);
            ent.created = dos_time(uint16_t(e[16] | e[17] << 8), uint16_t(e[14] | e[15] << 8));
            ent.modified = dos_time(uint16_t(e[24] | e[25] << 8), uint16_t(e[22] | e[23] << 8));

            if (!valid_cluster(start)) {
                if (ent.size > 0 || ent.is_dir) ent.note = "start cluster invalid; data location unknown (try Deep Scan)";
                if (!ent.is_dir) res.entries.push_back(std::move(ent));
                continue;
            }
            uint64_t need = ent.is_dir ? 1 : div_round_up(std::max<uint64_t>(ent.size, 1), b_.cluster_size);
            if (!deleted) {
                std::vector<uint32_t> cl;
                bool ok = chain(start, cl, ent.is_dir ? (1u << 20) : size_t(need) + 1);
                if (!ok) ent.note = "cluster chain broken";
                if (!ent.is_dir && cl.size() > need) cl.resize(size_t(need));
                ent.extents = to_extents(cl);
            } else {
                // Deleted: the FAT chain was zeroed. Assume contiguous
                // allocation and flag clusters that have been reused.
                ent.assumed_contiguous = true;
                uint64_t conflict = 0, n = 0;
                std::vector<uint32_t> cl;
                if (!ent.is_dir) {
                    for (; n < need && valid_cluster(start + n); ++n) {
                        uint32_t c = uint32_t(start + n);
                        if (fat_[c] != 0) ++conflict;
                        cl.push_back(c);
                    }
                } else {
                    // Extend a deleted directory while clusters stay free and
                    // still look like directory data.
                    for (uint64_t c = start; valid_cluster(c) && cl.size() < 256; ++c) {
                        if (c != start && fat_[c] != 0) break;
                        std::vector<uint8_t> buf(b_.cluster_size);
                        IoResult r = dev_.read_at(cluster_offset(c), buf.data(), buf.size());
                        if (r.status != IoStatus::Ok || !plausible_dir_cluster(buf.data(), buf.size())) break;
                        cl.push_back(uint32_t(c));
                        bool term = false;
                        for (size_t q = 0; q + 32 <= buf.size(); q += 32) if (buf[q] == 0) { term = true; break; }
                        if (term) break;
                    }
                }
                if (n < need && !ent.is_dir) ent.note = "file extends past end of volume";
                if (conflict) {
                    ent.alloc_conflict = true;
                    ent.note = std::to_string(conflict) + " of " + std::to_string(need) +
                               " clusters are now allocated to other files (likely overwritten)";
                }
                ent.extents = to_extents(cl);
            }
            if (ent.is_dir && d.depth < 64 && !ent.extents.empty() && seen.insert(ent.extents[0].offset).second) {
                // A deleted directory must still begin with "." / "..".
                bool ok = true;
                if (deleted) {
                    uint8_t hdr[64];
                    IoResult r = dev_.read_at(ent.extents[0].offset, hdr, 64);
                    ok = r.status == IoStatus::Ok && hdr[0] == '.' && hdr[32] == '.' && hdr[33] == '.';
                    if (!ok) ent.note = "directory contents overwritten";
                }
                if (ok) queue.push_back({ent.extents, ent.path, deleted, d.depth + 1});
            }
            res.entries.push_back(std::move(ent));
        }
    }

    // nt_case: byte 12 of the entry. Windows stores all-lowercase 8.3 names
    // without LFN entries and sets 0x08 (lowercase base) / 0x10 (lowercase ext).
    static std::string short_name(const uint8_t sn[11], bool deleted, uint8_t nt_case) {
        std::string base, ext;
        for (int i = 0; i < 8; ++i) base.push_back(char((nt_case & 0x08) ? std::tolower(sn[i]) : sn[i]));
        for (int i = 8; i < 11; ++i) ext.push_back(char((nt_case & 0x10) ? std::tolower(sn[i]) : sn[i]));
        if (deleted) base[0] = '_';
        while (!base.empty() && base.back() == ' ') base.pop_back();
        while (!ext.empty() && ext.back() == ' ') ext.pop_back();
        return ext.empty() ? base : base + "." + ext;
    }

    // Long file name entries are stored in reverse order before the short
    // entry. For deleted entries the ordinal byte is lost (0xE5) and the
    // checksum no longer matches because the first short-name byte was
    // overwritten; we recover it by trying all candidates.
    static std::string assemble_lfn(const std::vector<const uint8_t*>& lfn, uint8_t sn[11], bool deleted) {
        if (lfn.empty()) return {};
        uint8_t ck = lfn.back()[13];
        for (auto* e : lfn) if (e[13] != ck) return {};
        if (deleted) {
            bool found = false;
            uint8_t orig = sn[0];
            for (int c = 0x20; c < 0x100 && !found; ++c) {
                if (c == 0xE5 || c == 0x2E) continue;
                sn[0] = uint8_t(c);
                if (fat_lfn_checksum(sn) == ck) found = true;
            }
            if (!found) { sn[0] = orig; return {}; }
        } else if (fat_lfn_checksum(sn) != ck) {
            return {};
        }
        std::vector<uint8_t> u16;
        static const int pos[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
        for (auto it = lfn.rbegin(); it != lfn.rend(); ++it) {
            for (int p : pos) {
                uint8_t lo = (*it)[p], hi = (*it)[p + 1];
                if ((lo == 0 && hi == 0) || (lo == 0xFF && hi == 0xFF)) goto done;
                u16.push_back(lo); u16.push_back(hi);
            }
        }
    done:
        return utf16le_to_utf8(u16.data(), u16.size() / 2);
    }

    BlockDevice& dev_;
    const ProgressFn& progress_;
    Fat32Boot b_;
    std::vector<uint32_t> fat_;
    std::vector<uint32_t> mark_;
    uint32_t epoch_ = 0;
};

} // namespace

FsScanResult scan_fat(BlockDevice& volume, const ProgressFn& progress) {
    Fat32Scanner s(volume, progress);
    return s.run();
}

FsScanResult scan_fat32(BlockDevice& volume, const ProgressFn& progress) { return scan_fat(volume, progress); }

} // namespace arsh
