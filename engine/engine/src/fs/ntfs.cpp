// Independent NTFS parser: boot sector, MFT records, fixups, attributes,
// data runs, deleted-record detection and directory reconstruction.
#include "ntfs.hpp"
#include "../common/bytes.hpp"
#include <algorithm>
#include <cstring>
#include <map>
#include <unordered_map>

namespace arsh {

namespace {
constexpr uint32_t ATTR_STD_INFO = 0x10;
constexpr uint32_t ATTR_ATTR_LIST = 0x20;
constexpr uint32_t ATTR_FILE_NAME = 0x30;
constexpr uint32_t ATTR_DATA = 0x80;
constexpr uint32_t ATTR_END = 0xFFFFFFFFu;
constexpr uint64_t ROOT_RECORD = 5;
constexpr uint64_t MAX_RUNS = 1u << 20;

int64_t filetime_to_unix(uint64_t ft) {
    if (ft < 116444736000000000ULL) return 0;
    return int64_t((ft - 116444736000000000ULL) / 10000000ULL);
}
} // namespace

NtfsBoot parse_ntfs_boot(const uint8_t* sector, size_t len) {
    ByteView v(sector, len);
    require(len >= 512, "NTFS boot sector too small");
    require(v.equals(3, "NTFS    ", 8), "not an NTFS boot sector");
    NtfsBoot b;
    b.bytes_per_sector = v.u16le(11);
    require(b.bytes_per_sector >= 256 && b.bytes_per_sector <= 4096 && is_power_of_two(b.bytes_per_sector),
            "NTFS bytes per sector invalid");
    uint8_t spc_raw = v.u8(13);
    uint64_t spc = spc_raw <= 0x80 ? spc_raw : (uint64_t(1) << (256 - spc_raw));
    require(spc != 0 && is_power_of_two(spc) && spc <= 65536, "NTFS sectors per cluster invalid");
    b.cluster_size = uint32_t(checked_mul(spc, b.bytes_per_sector, "cluster size"));
    require(b.cluster_size <= (2u << 20), "NTFS cluster size too large");
    b.total_sectors = v.u64le(40);
    b.total_clusters = b.total_sectors / spc;
    require(b.total_clusters > 0, "NTFS total clusters zero");
    b.mft_lcn = v.u64le(48);
    b.mftmirr_lcn = v.u64le(56);
    require(b.mft_lcn < b.total_clusters, "NTFS MFT LCN outside volume");
    int8_t cpr = static_cast<int8_t>(v.u8(64));
    if (cpr > 0) b.record_size = uint32_t(checked_mul(uint64_t(cpr), b.cluster_size, "record size"));
    else {
        require(cpr >= -31 && cpr <= -1 && -cpr <= 16, "NTFS record size shift invalid");
        b.record_size = 1u << (-cpr);
    }
    require(b.record_size >= 256 && b.record_size <= 65536 && is_power_of_two(b.record_size),
            "NTFS MFT record size invalid");
    return b;
}

bool ntfs_apply_fixups(uint8_t* rec, size_t len) {
    ByteView v(rec, len);
    if (len < 48) return false;
    uint16_t usa_off = v.u16le(4);
    uint16_t usa_cnt = v.u16le(6);
    if (usa_cnt < 2) return false;
    size_t strides = usa_cnt - 1u;
    if (len % strides) return false;
    size_t stride = len / strides;
    if (stride < 256 || !range_within(usa_off, size_t(usa_cnt) * 2, len)) return false;
    uint16_t usn = v.u16le(usa_off);
    for (size_t i = 0; i < strides; ++i) {
        size_t pos = (i + 1) * stride - 2;
        uint16_t got = uint16_t(rec[pos] | (rec[pos + 1] << 8));
        if (got != usn) return false;
    }
    for (size_t i = 0; i < strides; ++i) {
        size_t pos = (i + 1) * stride - 2;
        rec[pos] = rec[usa_off + 2 + 2 * i];
        rec[pos + 1] = rec[usa_off + 3 + 2 * i];
    }
    return true;
}

std::vector<NtfsRun> ntfs_decode_runs(const uint8_t* p, size_t len, uint64_t start_vcn, uint64_t total_clusters) {
    std::vector<NtfsRun> runs;
    ByteView v(p, len);
    size_t off = 0;
    int64_t lcn = 0;
    uint64_t vcn = start_vcn;
    while (off < len) {
        uint8_t h = v.u8(off);
        if (h == 0) break;
        size_t lsz = h & 0x0F, osz = h >> 4;
        require(lsz >= 1 && lsz <= 8 && osz <= 8, "NTFS run header invalid");
        uint64_t rlen = v.uleN(off + 1, lsz);
        require(rlen > 0, "NTFS zero-length run");
        NtfsRun r{};
        r.vcn = vcn;
        r.length = rlen;
        if (osz == 0) {
            r.sparse = true;
        } else {
            int64_t delta = v.sleN(off + 1 + lsz, osz);
            // Overflow-safe signed add.
            if ((delta > 0 && lcn > INT64_MAX - delta) || (delta < 0 && lcn < INT64_MIN - delta))
                throw ParseError("NTFS run LCN overflow");
            lcn += delta;
            require(lcn >= 0, "NTFS negative LCN");
            require(range_within(uint64_t(lcn), rlen, total_clusters), "NTFS run outside volume");
            r.lcn = uint64_t(lcn);
        }
        runs.push_back(r);
        require(runs.size() <= MAX_RUNS, "NTFS too many runs");
        vcn = checked_add(vcn, rlen, "vcn");
        off += 1 + lsz + osz;
    }
    return runs;
}

namespace {

struct Attr {
    uint32_t type = 0;
    bool nonresident = false;
    std::string name;
    uint16_t flags = 0;
    ByteView value;       // resident value
    uint64_t start_vcn = 0, last_vcn = 0, alloc_size = 0, real_size = 0, init_size = 0;
    uint8_t cu_shift = 0;  // compression unit = 2^cu_shift clusters
    ByteView runs;        // non-resident run list bytes
};

// Iterates attributes of a fixed-up record with full bounds checking.
std::vector<Attr> parse_attributes(const uint8_t* rec, size_t rec_len) {
    std::vector<Attr> out;
    ByteView v(rec, rec_len);
    uint16_t first = v.u16le(20);
    uint32_t used = v.u32le(24);
    require(used <= rec_len && used >= 48, "NTFS record used size invalid");
    size_t off = first;
    int guard = 0;
    while (off + 16 <= used && guard++ < 512) {
        uint32_t type = v.u32le(off);
        if (type == ATTR_END) break;
        uint32_t alen = v.u32le(off + 4);
        require(alen >= 16 && range_within(off, alen, used), "NTFS attribute length invalid");
        ByteView a = v.sub(off, alen);
        Attr at;
        at.type = type;
        at.nonresident = a.u8(8) != 0;
        uint8_t nlen = a.u8(9);
        uint16_t noff = a.u16le(10);
        at.flags = a.u16le(12);
        if (nlen) {
            require(a.has(noff, size_t(nlen) * 2), "NTFS attribute name out of bounds");
            at.name = utf16le_to_utf8(a.data() + noff, nlen);
        }
        if (!at.nonresident) {
            uint32_t vlen = a.u32le(16);
            uint16_t voff = a.u16le(20);
            require(a.has(voff, vlen), "NTFS resident value out of bounds");
            at.value = a.sub(voff, vlen);
        } else {
            require(alen >= 64, "NTFS non-resident header too small");
            at.start_vcn = a.u64le(16);
            at.last_vcn = a.u64le(24);
            uint16_t roff = a.u16le(32);
            at.cu_shift = a.u8(34);
            at.alloc_size = a.u64le(40);
            at.real_size = a.u64le(48);
            at.init_size = a.u64le(56);
            require(roff < alen, "NTFS run list offset invalid");
            at.runs = a.sub(roff, alen - roff);
        }
        out.push_back(at);
        off += alen;
    }
    return out;
}

struct Node {
    std::string name;
    uint64_t parent = 0;
    uint16_t parent_seq = 0;
    uint16_t seq = 0;
    bool has_name = false;
    bool is_dir = false;
    bool in_use = false;
};

class NtfsScanner {
public:
    NtfsScanner(BlockDevice& dev, const ProgressFn& progress) : dev_(dev), progress_(progress) {}

    FsScanResult run() {
        FsScanResult res;
        res.kind = FsKind::NTFS;
        auto bs = read_bytes(dev_, 0, 512);
        try {
            boot_ = parse_ntfs_boot(bs.data(), bs.size());
        } catch (const ParseError&) {
            // Try the backup boot sector stored in the last sector of the volume.
            if (dev_.size() < 1024) throw;
            auto bk = read_bytes(dev_, dev_.size() - 512, 512);
            boot_ = parse_ntfs_boot(bk.data(), bk.size());
            res.warnings.push_back("primary NTFS boot sector damaged; using backup boot sector");
        }
        res.cluster_size = boot_.cluster_size;
        res.total_clusters = boot_.total_clusters;
        if (checked_mul(boot_.total_clusters, boot_.cluster_size) > dev_.size())
            res.warnings.push_back("volume is larger than the readable device (truncated image or partition)");
        load_mft(res);
        load_bitmap(res);
        scan_records(res);
        return res;
    }

private:
    // --- MFT location -----------------------------------------------------
    bool read_record_at(uint64_t byte_off, std::vector<uint8_t>& rec) {
        rec.resize(boot_.record_size);
        if (!range_within(byte_off, rec.size(), dev_.size())) return false;
        IoResult r = dev_.read_at(byte_off, rec.data(), rec.size());
        if (r.status == IoStatus::DeviceGone) throw IoError(r.status, byte_off, r.os_error, "device removed");
        if (r.status != IoStatus::Ok || r.bytes != rec.size()) return false;
        if (std::memcmp(rec.data(), "FILE", 4) != 0) return false;
        return ntfs_apply_fixups(rec.data(), rec.size());
    }

    void load_mft(FsScanResult& res) {
        std::vector<uint8_t> rec;
        uint64_t off = checked_mul(boot_.mft_lcn, boot_.cluster_size, "mft offset");
        bool ok = read_record_at(off, rec);
        if (!ok) {
            uint64_t moff = checked_mul(boot_.mftmirr_lcn, boot_.cluster_size, "mftmirr offset");
            ok = read_record_at(moff, rec);
            if (ok) res.warnings.push_back("$MFT record 0 damaged; using $MFTMirr");
        }
        require(ok, "$MFT record 0 unreadable in both MFT and mirror (use Deep Scan)");
        auto attrs = parse_attributes(rec.data(), rec.size());
        std::vector<NtfsRun> runs;
        uint64_t real = 0;
        for (auto& a : attrs) {
            if (a.type == ATTR_DATA && a.name.empty() && a.nonresident) {
                auto r = ntfs_decode_runs(a.runs.data(), a.runs.size(), a.start_vcn, boot_.total_clusters);
                runs.insert(runs.end(), r.begin(), r.end());
                if (a.start_vcn == 0) real = a.real_size;
            }
        }
        require(!runs.empty() && real >= boot_.record_size, "$MFT has no data runs");
        for (auto& r : runs) {
            require(!r.sparse, "$MFT data cannot be sparse");
            mft_extents_.push_back({checked_mul(r.lcn, boot_.cluster_size), checked_mul(r.length, boot_.cluster_size), false});
        }
        uint64_t covered = 0;
        for (auto& e : mft_extents_) covered = checked_add(covered, e.length);
        record_count_ = std::min(real, covered) / boot_.record_size;
        require(record_count_ > 0 && record_count_ < (uint64_t(1) << 32), "MFT record count invalid");
    }

    bool record_offset(uint64_t index, uint64_t& out) const {
        uint64_t byte = checked_mul(index, boot_.record_size);
        for (auto& e : mft_extents_) {
            if (byte < e.length) { out = e.offset + byte; return true; }
            byte -= e.length;
        }
        return false;
    }

    bool read_record(uint64_t index, std::vector<uint8_t>& rec) {
        uint64_t off;
        if (!record_offset(index, off)) return false;
        return read_record_at(off, rec);
    }

    void load_bitmap(FsScanResult& res) {
        std::vector<uint8_t> rec;
        if (!read_record(6, rec)) { res.warnings.push_back("$Bitmap unreadable; allocation checks disabled"); return; }
        try {
            auto attrs = parse_attributes(rec.data(), rec.size());
            for (auto& a : attrs) {
                if (a.type != ATTR_DATA || !a.name.empty()) continue;
                uint64_t need = div_round_up(boot_.total_clusters, 8);
                if (!a.nonresident) { bitmap_.assign(a.value.data(), a.value.data() + a.value.size()); break; }
                require(a.real_size <= (uint64_t(1) << 32), "$Bitmap too large");
                auto runs = ntfs_decode_runs(a.runs.data(), a.runs.size(), a.start_vcn, boot_.total_clusters);
                bitmap_.assign(size_t(std::min<uint64_t>(a.real_size, need + 8)), 0);
                uint64_t pos = 0;
                for (auto& r : runs) {
                    if (pos >= bitmap_.size()) break;
                    uint64_t bytes = std::min<uint64_t>(checked_mul(r.length, boot_.cluster_size), bitmap_.size() - pos);
                    if (!r.sparse) read_exact(dev_, r.lcn * boot_.cluster_size, bitmap_.data() + pos, size_t(bytes));
                    pos += bytes;
                }
                break;
            }
        } catch (const std::exception& e) {
            bitmap_.clear();
            res.warnings.push_back(std::string("$Bitmap damaged: ") + e.what());
        }
    }

    bool cluster_allocated(uint64_t lcn) const {
        if (bitmap_.empty() || lcn / 8 >= bitmap_.size()) return false;
        return (bitmap_[size_t(lcn / 8)] >> (lcn % 8)) & 1;
    }

    // --- Record scan ------------------------------------------------------
    struct Parsed {
        bool ok = false;
        bool in_use = false, is_dir = false;
        uint16_t seq = 0;
        std::string name;
        int name_rank = -1;
        uint64_t parent = 0;
        uint16_t parent_seq = 0;
        int64_t created = 0, modified = 0;
        bool has_data = false, resident = false, compressed = false, encrypted = false;
        std::vector<uint8_t> resident_data;
        uint64_t real_size = 0, init_size = 0;
        uint32_t cu_bytes = 0;
        std::vector<NtfsRun> runs;
        struct Stream {
            bool resident = false, compressed = false, encrypted = false;
            std::vector<uint8_t> resident_data;
            uint64_t real_size = 0, init_size = 0;
            uint32_t cu_bytes = 0;
            std::vector<NtfsRun> runs;
        };
        std::map<std::string, Stream> streams; // named $DATA attributes (alternate data streams)
        std::vector<uint64_t> ext_records; // from $ATTRIBUTE_LIST
        std::string error;
    };

    // Compression unit in bytes for an LZNT1-compressed attribute (0 if unusable).
    uint32_t cu_bytes(const Attr& a) const {
        if (!(a.flags & 0x0001) || a.cu_shift == 0 || a.cu_shift > 8) return 0;
        uint64_t b = (uint64_t(1) << a.cu_shift) * boot_.cluster_size;
        return b <= (1u << 20) ? uint32_t(b) : 0; // NTFS only compresses with clusters <= 4 KiB (unit 64 KiB)
    }

    static int ns_rank(uint8_t ns) {
        switch (ns) { case 1: return 3; case 3: return 3; case 0: return 2; case 2: return 1; default: return 0; }
    }

    void absorb_attrs(const std::vector<Attr>& attrs, Parsed& p, bool base, uint64_t self) {
        for (auto& a : attrs) {
            if (a.type == ATTR_STD_INFO && !a.nonresident && a.value.size() >= 16 && base) {
                p.created = filetime_to_unix(a.value.u64le(0));
                p.modified = filetime_to_unix(a.value.u64le(8));
            } else if (a.type == ATTR_FILE_NAME && !a.nonresident && a.value.size() >= 66) {
                uint8_t nlen = a.value.u8(64), ns = a.value.u8(65);
                if (!a.value.has(66, size_t(nlen) * 2)) continue;
                int rk = ns_rank(ns);
                if (rk > p.name_rank) {
                    p.name_rank = rk;
                    p.name = utf16le_to_utf8(a.value.data() + 66, nlen);
                    uint64_t ref = a.value.u64le(0);
                    p.parent = ref & 0xFFFFFFFFFFFFULL;
                    p.parent_seq = uint16_t(ref >> 48);
                    if (!p.created) p.created = filetime_to_unix(a.value.u64le(8));
                    if (!p.modified) p.modified = filetime_to_unix(a.value.u64le(16));
                    if (!p.has_data && !p.real_size) p.real_size = a.value.u64le(48);
                }
            } else if (a.type == ATTR_DATA && a.name.empty()) {
                p.has_data = true;
                p.compressed = p.compressed || (a.flags & 0x0001);
                p.encrypted = p.encrypted || (a.flags & 0x4000);
                if (!a.nonresident) {
                    p.resident = true;
                    p.resident_data.assign(a.value.data(), a.value.data() + a.value.size());
                    p.real_size = a.value.size();
                    p.init_size = p.real_size;
                } else {
                    auto r = ntfs_decode_runs(a.runs.data(), a.runs.size(), a.start_vcn, boot_.total_clusters);
                    p.runs.insert(p.runs.end(), r.begin(), r.end());
                    if (a.start_vcn == 0) { p.real_size = a.real_size; p.init_size = a.init_size; p.cu_bytes = cu_bytes(a); }
                }
            } else if (a.type == ATTR_DATA) {
                Parsed::Stream& st = p.streams[a.name];
                st.compressed = st.compressed || (a.flags & 0x0001);
                st.encrypted = st.encrypted || (a.flags & 0x4000);
                if (!a.nonresident) {
                    st.resident = true;
                    st.resident_data.assign(a.value.data(), a.value.data() + a.value.size());
                    st.real_size = st.init_size = a.value.size();
                } else {
                    auto r = ntfs_decode_runs(a.runs.data(), a.runs.size(), a.start_vcn, boot_.total_clusters);
                    st.runs.insert(st.runs.end(), r.begin(), r.end());
                    if (a.start_vcn == 0) { st.real_size = a.real_size; st.init_size = a.init_size; st.cu_bytes = cu_bytes(a); }
                }
            } else if (a.type == ATTR_ATTR_LIST && base) {
                std::vector<uint8_t> list;
                if (!a.nonresident) list.assign(a.value.data(), a.value.data() + a.value.size());
                else if (a.real_size <= (1u << 20)) {
                    auto r = ntfs_decode_runs(a.runs.data(), a.runs.size(), a.start_vcn, boot_.total_clusters);
                    list.resize(size_t(a.real_size));
                    uint64_t pos = 0;
                    for (auto& run : r) {
                        if (pos >= list.size()) break;
                        uint64_t n = std::min<uint64_t>(run.length * boot_.cluster_size, list.size() - pos);
                        if (!run.sparse) read_exact(dev_, run.lcn * boot_.cluster_size, list.data() + pos, size_t(n));
                        pos += n;
                    }
                }
                ByteView lv(list);
                size_t off = 0;
                while (off + 26 <= lv.size()) {
                    uint32_t t = lv.u32le(off);
                    uint16_t rl = lv.u16le(off + 4);
                    if (rl < 26 || !lv.has(off, rl)) break;
                    uint64_t rec = lv.u64le(off + 16) & 0xFFFFFFFFFFFFULL;
                    if (t == ATTR_DATA && rec != self &&
                        std::find(p.ext_records.begin(), p.ext_records.end(), rec) == p.ext_records.end())
                        p.ext_records.push_back(rec);
                    off += rl;
                }
            }
        }
    }

    Parsed parse_record(uint64_t index, std::vector<uint8_t>& rec) {
        Parsed p;
        ByteView v(rec);
        p.seq = v.u16le(16);
        uint16_t flags = v.u16le(22);
        p.in_use = flags & 0x01;
        p.is_dir = flags & 0x02;
        auto attrs = parse_attributes(rec.data(), rec.size());
        absorb_attrs(attrs, p, true, index);
        // Extension records referenced from $ATTRIBUTE_LIST (heavily fragmented files).
        std::vector<uint8_t> ext;
        for (uint64_t r : std::vector<uint64_t>(p.ext_records)) {
            if (r >= record_count_ || !read_record(r, ext)) continue;
            ByteView ev(ext);
            if ((ev.u64le(32) & 0xFFFFFFFFFFFFULL) != index) continue; // not ours (reused)
            try { absorb_attrs(parse_attributes(ext.data(), ext.size()), p, false, r); } catch (const ParseError&) {}
        }
        auto by_vcn = [](const NtfsRun& a, const NtfsRun& b) { return a.vcn < b.vcn; };
        std::sort(p.runs.begin(), p.runs.end(), by_vcn);
        for (auto& kv : p.streams) std::sort(kv.second.runs.begin(), kv.second.runs.end(), by_vcn);
        p.ok = true;
        return p;
    }

    std::string build_path(uint64_t idx, bool& orphan) {
        std::vector<std::string> parts;
        uint64_t cur = idx;
        orphan = false;
        for (int depth = 0; depth < 256; ++depth) {
            const Node& n = nodes_[cur];
            if (cur == ROOT_RECORD) break;
            parts.push_back(n.name);
            uint64_t par = n.parent;
            if (par == ROOT_RECORD) { cur = par; break; }
            bool valid = par < nodes_.size() && nodes_[par].has_name && nodes_[par].is_dir && par != cur;
            if (valid) {
                uint16_t ps = nodes_[par].seq;
                // A freed record's sequence number is incremented when the
                // parent directory itself was deleted.
                valid = ps == n.parent_seq || (!nodes_[par].in_use && ps == uint16_t(n.parent_seq + 1));
            }
            if (!valid) { orphan = true; break; }
            cur = par;
            if (depth == 255) orphan = true;
        }
        std::string path = orphan ? "\\$Orphans" : "";
        for (auto it = parts.rbegin(); it != parts.rend(); ++it) path += "\\" + *it;
        return path;
    }

    void scan_records(FsScanResult& res) {
        nodes_.assign(size_t(record_count_), Node{});
        std::vector<Parsed> keep; // only records we will emit
        std::vector<uint64_t> keep_idx;
        std::vector<uint8_t> chunk;
        const size_t per_chunk = std::max<size_t>(1, (1u << 20) / boot_.record_size);
        uint64_t torn = 0, bad = 0;
        std::vector<uint8_t> rec(boot_.record_size);
        for (uint64_t base = 0; base < record_count_; base += per_chunk) {
            if (progress_ && !progress_(base, record_count_)) { res.cancelled = true; return; }
            uint64_t n = std::min<uint64_t>(per_chunk, record_count_ - base);
            for (uint64_t i = 0; i < n; ++i) {
                uint64_t idx = base + i;
                uint64_t off;
                if (!record_offset(idx, off)) break;
                IoResult r = dev_.read_at(off, rec.data(), rec.size());
                if (r.status == IoStatus::DeviceGone) throw IoError(r.status, off, r.os_error, "device removed during scan");
                if (r.status != IoStatus::Ok || r.bytes != rec.size()) { ++bad; continue; }
                if (std::memcmp(rec.data(), "FILE", 4) != 0) continue;
                if (!ntfs_apply_fixups(rec.data(), rec.size())) { ++torn; continue; }
                ByteView v(rec);
                if ((v.u64le(32) & 0xFFFFFFFFFFFFULL) != 0) continue; // extension record
                Parsed p;
                try {
                    p = parse_record(idx, rec);
                } catch (const ParseError&) {
                    ++bad;
                    continue;
                } catch (const IoError& e) {
                    if (e.status == IoStatus::DeviceGone) throw;
                    ++bad;
                    continue;
                }
                if (p.name_rank < 0) continue;
                Node& nd = nodes_[size_t(idx)];
                nd.name = p.name; nd.parent = p.parent; nd.parent_seq = p.parent_seq; nd.seq = p.seq;
                nd.has_name = true; nd.is_dir = p.is_dir; nd.in_use = p.in_use;
                if (idx < 16 && idx != ROOT_RECORD) continue; // NTFS metafiles
                if (idx == ROOT_RECORD) continue;
                keep.push_back(std::move(p));
                keep_idx.push_back(idx);
            }
        }
        if (torn) res.warnings.push_back(std::to_string(torn) + " MFT records failed fixup validation (torn writes) and were skipped");
        if (bad) res.warnings.push_back(std::to_string(bad) + " MFT records were unreadable or malformed and were skipped");

        for (size_t k = 0; k < keep.size(); ++k) {
            Parsed& p = keep[k];
            FsEntry e;
            e.id = keep_idx[k];
            e.parent_id = p.parent;
            e.name = p.name;
            e.is_dir = p.is_dir;
            e.deleted = !p.in_use;
            e.created = p.created;
            e.modified = p.modified;
            e.path = build_path(e.id, e.orphan);
            if (e.path.rfind("\\$Extend", 0) == 0) continue;
            if (!e.is_dir) {
                fill_data(e, p.real_size, p.init_size, p.resident, std::move(p.resident_data), p.runs, p.compressed,
                          p.cu_bytes, p.encrypted);
            }
            std::vector<FsEntry> streams;
            for (auto& kv : p.streams) {
                const auto& st = kv.second;
                FsEntry se;
                se.id = e.id;
                se.parent_id = e.parent_id;
                se.name = e.name + ":" + kv.first;
                se.path = e.path + ":" + kv.first;
                se.deleted = e.deleted;
                se.created = e.created;
                se.modified = e.modified;
                se.orphan = e.orphan;
                se.is_stream = true;
                fill_data(se, st.real_size, st.init_size, st.resident, std::vector<uint8_t>(st.resident_data), st.runs,
                          st.compressed, st.cu_bytes, st.encrypted);
                se.note = (se.note.empty() ? "" : se.note + "; ") + "alternate data stream of " + e.name;
                streams.push_back(std::move(se));
            }
            res.entries.push_back(std::move(e));
            for (auto& se : streams) res.entries.push_back(std::move(se));
        }
        if (progress_) progress_(record_count_, record_count_);
    }

    void fill_data(FsEntry& e, uint64_t real, uint64_t init, bool resident, std::vector<uint8_t>&& rdata,
                   const std::vector<NtfsRun>& runs, bool compressed, uint32_t cu, bool encrypted) {
        e.size = real;
        e.compressed = compressed;
        e.encrypted = encrypted;
        if (init < real && !compressed) e.valid_size = init;
        if (resident) {
            e.resident = true;
            e.resident_data = std::move(rdata);
            // A resident value is stored uncompressed even on compressed volumes.
            e.compressed = false;
        } else {
            uint64_t conflict = 0, total = 0;
            for (auto& r : runs) {
                Extent x;
                x.sparse = r.sparse;
                x.offset = r.sparse ? 0 : r.lcn * boot_.cluster_size;
                x.length = r.length * boot_.cluster_size;
                e.extents.push_back(x);
                if (e.deleted && !r.sparse) {
                    for (uint64_t c = 0; c < r.length; ++c) {
                        ++total;
                        if (cluster_allocated(r.lcn + c)) ++conflict;
                    }
                }
            }
            uint64_t have = 0;
            for (auto& x : e.extents) have += x.length;
            if (have < e.size && !compressed) e.note = "data runs cover less than file size";
            if (conflict) {
                e.alloc_conflict = true;
                e.note = std::to_string(conflict) + " of " + std::to_string(total) +
                         " clusters are now allocated to other files (likely overwritten)";
            }
            if (e.compressed) {
                e.compression_unit = cu;
                std::string n = cu ? "NTFS-compressed (LZNT1), decompressed during recovery"
                                   : "NTFS-compressed with an unsupported compression unit";
                e.note = e.note.empty() ? n : e.note + "; " + n;
            }
        }
        if (e.encrypted) e.note = "EFS-encrypted stream (cannot be decrypted)";
    }

    BlockDevice& dev_;
    const ProgressFn& progress_;
    NtfsBoot boot_;
    std::vector<Extent> mft_extents_;
    uint64_t record_count_ = 0;
    std::vector<uint8_t> bitmap_;
    std::vector<Node> nodes_;
};

} // namespace

FsScanResult scan_ntfs(BlockDevice& volume, const ProgressFn& progress) {
    NtfsScanner s(volume, progress);
    return s.run();
}

} // namespace arsh
