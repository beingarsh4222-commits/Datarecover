// Independent exFAT parser: boot region (with checksum), allocation bitmap,
// FAT, directory entry sets (live and deleted) and cluster mapping.
#include "exfat.hpp"
#include "../common/bytes.hpp"
#include "dostime.hpp"
#include <algorithm>
#include <cstring>
#include <deque>
#include <set>

namespace arsh {

ExfatBoot parse_exfat_boot(const uint8_t* sector, size_t len) {
    ByteView v(sector, len);
    require(len >= 512 && v.equals(3, "EXFAT   ", 8) && v.u16le(510) == 0xAA55, "not an exFAT boot sector");
    for (int i = 11; i < 64; ++i) require(sector[i] == 0, "exFAT MustBeZero region not zero");
    ExfatBoot b;
    uint8_t bps_shift = v.u8(108), spc_shift = v.u8(109);
    require(bps_shift >= 9 && bps_shift <= 12, "exFAT BytesPerSectorShift invalid");
    require(spc_shift <= 25 - bps_shift, "exFAT SectorsPerClusterShift invalid");
    b.bytes_per_sector = 1u << bps_shift;
    b.cluster_size = 1u << (bps_shift + spc_shift);
    b.volume_sectors = v.u64le(72);
    b.fat_offset = uint64_t(v.u32le(80)) << bps_shift;
    b.fat_length = uint64_t(v.u32le(84)) << bps_shift;
    b.heap_offset = uint64_t(v.u32le(88)) << bps_shift;
    b.cluster_count = v.u32le(92);
    b.root_cluster = v.u32le(96);
    b.num_fats = v.u8(110);
    require(b.num_fats == 1 || b.num_fats == 2, "exFAT NumberOfFats invalid");
    require(b.cluster_count > 0 && b.cluster_count <= 0xFFFFFFF5u, "exFAT ClusterCount invalid");
    require(b.fat_length / 4 >= uint64_t(b.cluster_count) + 2, "exFAT FAT too small");
    uint64_t vol_bytes = checked_mul(b.volume_sectors, b.bytes_per_sector);
    uint64_t heap_end = checked_add(b.heap_offset, checked_mul(b.cluster_count, b.cluster_size));
    require(heap_end <= vol_bytes, "exFAT cluster heap beyond volume");
    require(b.root_cluster >= 2 && b.root_cluster < uint64_t(b.cluster_count) + 2, "exFAT root cluster invalid");
    return b;
}

bool exfat_boot_checksum_ok(const uint8_t* region, size_t len, uint32_t bps) {
    if (len < size_t(bps) * 12) return false;
    uint32_t sum = 0;
    for (size_t i = 0; i < size_t(bps) * 11; ++i) {
        if (i == 106 || i == 107 || i == 112) continue;
        sum = ((sum & 1) ? 0x80000000u : 0) + (sum >> 1) + region[i];
    }
    ByteView v(region, len);
    for (size_t o = size_t(bps) * 11; o < size_t(bps) * 12; o += 4)
        if (v.u32le(o) != sum) return false;
    return true;
}

uint16_t exfat_entry_set_checksum(const uint8_t* e, size_t count) {
    uint16_t sum = 0;
    for (size_t i = 0; i < count * 32; ++i) {
        if (i == 2 || i == 3) continue;
        uint8_t b = e[i];
        if (i % 32 == 0) b |= 0x80; // deleted sets have the InUse bit cleared
        sum = uint16_t(((sum & 1) ? 0x8000 : 0) + (sum >> 1) + b);
    }
    return sum;
}

namespace {

class ExfatScanner {
public:
    ExfatScanner(BlockDevice& d, const ProgressFn& p) : dev_(d), progress_(p) {}

    FsScanResult run() {
        FsScanResult res;
        res.kind = FsKind::ExFAT;
        load_boot(res);
        res.cluster_size = b_.cluster_size;
        res.total_clusters = b_.cluster_count;
        load_fat(res);
        walk(res);
        return res;
    }

private:
    void load_boot(FsScanResult& res) {
        // Main boot region = sectors 0..11, backup = 12..23. Sector size is
        // not known before parsing, so read with 512 first.
        for (int region = 0; region < 2; ++region) {
            try {
                auto first = read_bytes(dev_, 0, 512);
                uint32_t bps = 1u << std::clamp<int>(first[108], 9, 12);
                uint64_t base = uint64_t(region) * 12 * bps;
                auto reg = read_bytes(dev_, base, size_t(bps) * 12);
                ExfatBoot b = parse_exfat_boot(reg.data(), reg.size());
                if (!exfat_boot_checksum_ok(reg.data(), reg.size(), b.bytes_per_sector)) {
                    res.warnings.push_back(region == 0 ? "main boot region checksum mismatch" : "backup boot region checksum mismatch");
                    continue;
                }
                if (region == 1) res.warnings.push_back("main exFAT boot region damaged; using backup boot region");
                b_ = b;
                return;
            } catch (const ParseError& e) {
                res.warnings.push_back(std::string(region == 0 ? "main" : "backup") + " exFAT boot region invalid: " + e.what());
            }
        }
        throw ParseError("no valid exFAT boot region (use Deep Scan)");
    }

    void load_fat(FsScanResult& res) {
        size_t entries = size_t(b_.cluster_count) + 2;
        std::vector<uint8_t> buf(entries * 4);
        IoResult r = dev_.read_at(b_.fat_offset, buf.data(), buf.size());
        if (r.status == IoStatus::DeviceGone) throw IoError(r.status, b_.fat_offset, r.os_error, "device removed");
        fat_.assign(entries, 0);
        if (r.status != IoStatus::Ok || r.bytes != buf.size()) { res.warnings.push_back("FAT unreadable; chains assumed contiguous"); return; }
        ByteView v(buf);
        for (size_t i = 0; i < entries; ++i) fat_[i] = v.u32le(i * 4);
    }

    bool valid_cluster(uint64_t c) const { return c >= 2 && c < uint64_t(b_.cluster_count) + 2; }
    uint64_t cluster_offset(uint64_t c) const { return b_.heap_offset + (c - 2) * uint64_t(b_.cluster_size); }
    bool allocated(uint64_t c) const {
        uint64_t i = c - 2;
        if (bitmap_.empty() || i / 8 >= bitmap_.size()) return false;
        return (bitmap_[size_t(i / 8)] >> (i % 8)) & 1;
    }

    bool chain(uint32_t start, std::vector<uint32_t>& out, uint64_t max) {
        out.clear();
        if (mark_.size() != fat_.size()) mark_.assign(fat_.size(), 0);
        if (++epoch_ == 0) { std::fill(mark_.begin(), mark_.end(), 0); epoch_ = 1; }
        uint32_t c = start;
        while (valid_cluster(c)) {
            if (mark_[c] == epoch_) return false; // loop
            mark_[c] = epoch_;
            out.push_back(c);
            if (out.size() > max) return false;
            uint32_t nx = fat_[c];
            if (nx == 0xFFFFFFFFu) return true;
            if (!valid_cluster(nx)) return false;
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

    struct Dir { std::vector<Extent> extents; std::string path; bool deleted; int depth; };

    void walk(FsScanResult& res) {
        std::vector<uint32_t> cl;
        if (!chain(b_.root_cluster, cl, 1u << 16)) res.warnings.push_back("root directory chain damaged");
        std::deque<Dir> q;
        q.push_back({to_extents(cl), "", false, 0});
        // First pass over root: find the allocation bitmap so allocation
        // conflicts can be detected for everything below.
        {
            auto data = read_extents(q.front().extents, 1u << 20);
            for (size_t o = 0; o + 32 <= data.size(); o += 32) {
                if (data[o] == 0x81) {
                    ByteView v(data.data() + o, 32);
                    uint32_t fc = v.u32le(20);
                    uint64_t len = v.u64le(24);
                    std::vector<uint32_t> bc;
                    if (valid_cluster(fc) && len <= (uint64_t(b_.cluster_count) + 7) / 8 + b_.cluster_size) {
                        if (!chain(fc, bc, div_round_up(len, b_.cluster_size) + 1)) {
                            bc.clear();
                            for (uint64_t i = 0; i < div_round_up(len, b_.cluster_size); ++i) bc.push_back(uint32_t(fc + i));
                        }
                        bitmap_ = read_extents(to_extents(bc), size_t(len));
                    }
                    break;
                }
                if (data[o] == 0x83) {
                    uint8_t n = std::min<uint8_t>(data[o + 1], 11);
                    res.label = utf16le_to_utf8(data.data() + o + 2, n);
                }
            }
            if (bitmap_.empty()) res.warnings.push_back("allocation bitmap not found; overwrite detection disabled");
        }
        std::set<uint64_t> seen;
        uint64_t done = 0;
        while (!q.empty()) {
            Dir d = std::move(q.front());
            q.pop_front();
            if (progress_ && !progress_(done, done + q.size() + 1)) { res.cancelled = true; return; }
            ++done;
            auto data = read_extents(d.extents, 256u << 20);
            parse_dir(res, data, d, q, seen);
        }
        if (progress_) progress_(done, done);
    }

    void parse_dir(FsScanResult& res, const std::vector<uint8_t>& data, const Dir& d, std::deque<Dir>& q,
                   std::set<uint64_t>& seen) {
        size_t n_entries = data.size() / 32;
        for (size_t i = 0; i < n_entries; ++i) {
            const uint8_t* e = data.data() + i * 32;
            uint8_t type = e[0];
            if (type == 0x00) break; // end-of-directory marker
            if ((type & 0x7F) != 0x05) continue;
            bool live = type & 0x80;
            uint8_t sec = e[1];
            if (sec < 2 || sec > 18 || i + sec >= n_entries) continue;
            const uint8_t* s = e + 32;
            uint8_t want_stream = live ? 0xC0 : 0x40, want_name = live ? 0xC1 : 0x41;
            if (s[0] != want_stream) continue;
            bool names_ok = true;
            for (uint8_t k = 2; k <= sec; ++k) if (e[32 * k] != want_name) { names_ok = false; break; }
            if (!names_ok) continue; // partially overwritten set

            ByteView fv(e, 32), sv(s, 32);
            uint16_t stored = fv.u16le(2);
            bool ck_ok = exfat_entry_set_checksum(e, size_t(sec) + 1) == stored;
            uint16_t attrs = fv.u16le(4);
            uint32_t created = fv.u32le(8), modified = fv.u32le(12);
            uint8_t flags = sv.u8(1);
            uint8_t name_len = sv.u8(3);
            uint64_t valid_len = sv.u64le(8);
            uint32_t first = sv.u32le(20);
            uint64_t data_len = sv.u64le(24);

            std::vector<uint8_t> u16;
            for (uint8_t k = 2; k <= sec && u16.size() / 2 < name_len; ++k)
                for (int c = 0; c < 15 && u16.size() / 2 < name_len; ++c) {
                    u16.push_back(e[32 * k + 2 + 2 * c]);
                    u16.push_back(e[32 * k + 3 + 2 * c]);
                }
            FsEntry ent;
            ent.id = (d.extents.empty() ? 0 : d.extents[0].offset) + i * 32;
            ent.name = sanitize_file_name(utf16le_to_utf8(u16.data(), u16.size() / 2));
            ent.path = d.path + "\\" + ent.name;
            ent.is_dir = attrs & 0x10;
            ent.deleted = !live || d.deleted;
            ent.created = dos_time(uint16_t(created >> 16), uint16_t(created & 0xFFFF));
            ent.modified = dos_time(uint16_t(modified >> 16), uint16_t(modified & 0xFFFF));
            ent.size = ent.is_dir ? 0 : data_len;
            if (!ent.is_dir && valid_len < data_len) ent.valid_size = valid_len;
            if (!ck_ok) ent.note = "entry set checksum mismatch (metadata partly damaged)";

            if (data_len > 0 && valid_cluster(first)) {
                uint64_t need = div_round_up(data_len, b_.cluster_size);
                bool nofat = flags & 0x02;
                std::vector<uint32_t> cl;
                bool chain_ok = false;
                if (!nofat) chain_ok = chain(first, cl, need) && cl.size() == need;
                if (!chain_ok) {
                    cl.clear();
                    for (uint64_t k = 0; k < need && valid_cluster(first + k); ++k) cl.push_back(uint32_t(first + k));
                    if (!nofat) ent.assumed_contiguous = true;
                    if (cl.size() < need) ent.note = "data extends past end of volume";
                }
                if (ent.deleted) {
                    uint64_t conflict = 0;
                    for (uint32_t c : cl) if (allocated(c)) ++conflict;
                    if (conflict) {
                        ent.alloc_conflict = true;
                        ent.note = std::to_string(conflict) + " of " + std::to_string(cl.size()) +
                                   " clusters are now allocated to other files (likely overwritten)";
                    }
                }
                ent.extents = to_extents(cl);
            } else if (data_len > 0) {
                ent.note = "first cluster invalid; data location unknown (try Deep Scan)";
            }
            if (ent.is_dir && d.depth < 64 && !ent.extents.empty() && seen.insert(ent.extents[0].offset).second)
                q.push_back({ent.extents, ent.path, ent.deleted, d.depth + 1});
            res.entries.push_back(std::move(ent));
            i += sec;
        }
    }

    BlockDevice& dev_;
    const ProgressFn& progress_;
    ExfatBoot b_;
    std::vector<uint32_t> fat_;
    std::vector<uint8_t> bitmap_;
    std::vector<uint32_t> mark_;
    uint32_t epoch_ = 0;
};

} // namespace

FsScanResult scan_exfat(BlockDevice& volume, const ProgressFn& progress) {
    ExfatScanner s(volume, progress);
    return s.run();
}

} // namespace arsh
