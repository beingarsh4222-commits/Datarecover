#include "lostpart.hpp"
#include "exfat.hpp"
#include "fat32.hpp"
#include "ntfs.hpp"
#include "../common/bytes.hpp"
#include <algorithm>
#include <cstring>
#include <map>

namespace arsh {

namespace {

bool read_at(BlockDevice& d, uint64_t off, uint8_t* buf, size_t n) {
    if (!range_within(off, n, d.size())) return false;
    IoResult r = d.read_at(off, buf, n);
    if (r.status == IoStatus::DeviceGone) throw IoError(r.status, off, r.os_error, "device removed");
    return r.status == IoStatus::Ok && r.bytes == n;
}

// Checks an NTFS volume assumed to start at `vol`: $MFT record 0 must carry
// the FILE signature and name itself "$MFT".
bool ntfs_ok(BlockDevice& d, uint64_t vol, const NtfsBoot& b, std::string& ev) {
    uint64_t mft = vol + b.mft_lcn * uint64_t(b.cluster_size);
    std::vector<uint8_t> rec(b.record_size);
    if (!read_at(d, mft, rec.data(), rec.size())) {
        uint64_t mirr = vol + b.mftmirr_lcn * uint64_t(b.cluster_size);
        if (!read_at(d, mirr, rec.data(), rec.size())) return false;
        ev = "$MFTMirr record 0 found";
    } else {
        ev = "$MFT record 0 found";
    }
    if (std::memcmp(rec.data(), "FILE", 4) != 0) return false;
    // "$MFT" in UTF-16 inside the $FILE_NAME attribute.
    static const uint8_t name[] = {'$', 0, 'M', 0, 'F', 0, 'T', 0};
    return std::search(rec.begin(), rec.end(), std::begin(name), std::end(name)) != rec.end();
}

// FAT[0] holds the media descriptor in its low byte and all ones above it.
bool fat_ok(BlockDevice& d, uint64_t vol, const Fat32Boot& b, uint8_t media, std::string& ev) {
    uint8_t f[4];
    if (!read_at(d, vol + b.fat_offset, f, 4)) return false;
    bool ok = f[0] == media && f[1] == 0xFF && (b.fat_bits == 12 || f[2] == 0xFF || b.fat_bits == 16);
    if (b.fat_bits == 32) ok = ok && (f[3] & 0x0F) == 0x0F;
    if (ok) ev = "FAT media descriptor matches boot sector";
    return ok;
}

bool exfat_region_ok(BlockDevice& d, uint64_t at, const ExfatBoot& b) {
    std::vector<uint8_t> region(size_t(12) * b.bytes_per_sector);
    if (!read_at(d, at, region.data(), region.size())) return false;
    try { parse_exfat_boot(region.data(), b.bytes_per_sector); } catch (const ParseError&) { return false; }
    return exfat_boot_checksum_ok(region.data(), region.size(), b.bytes_per_sector);
}

// exFAT FAT[0] = media descriptor F8 FF FF FF, FAT[1] = FF FF FF FF.
bool exfat_fat_ok(BlockDevice& d, uint64_t vol, const ExfatBoot& b) {
    uint8_t f[8];
    if (!read_at(d, vol + b.fat_offset, f, 8)) return false;
    static const uint8_t want[8] = {0xF8, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    return std::memcmp(f, want, 8) == 0;
}

bool same_sector(BlockDevice& d, uint64_t at, const uint8_t* s) {
    uint8_t o[512];
    return read_at(d, at, o, 512) && std::memcmp(o, s, 512) == 0;
}

} // namespace

std::vector<LostPartition> find_lost_partitions(BlockDevice& disk, uint64_t start, uint64_t end,
                                                const ProgressFn& progress, bool* cancelled) {
    if (cancelled) *cancelled = false;
    end = std::min(end, disk.size());
    start = start / 512 * 512;
    std::map<uint64_t, LostPartition> found; // by offset
    std::vector<std::string> warn;
    std::vector<PartitionInfo> table;
    try { table = read_partitions(disk, &warn); } catch (const std::exception&) {}

    auto add = [&](LostPartition p) {
        if (p.offset + p.length > disk.size()) p.truncated = true;
        auto it = found.find(p.offset);
        if (it != found.end()) {
            // Prefer the primary boot sector's description.
            if (it->second.found_by != "boot sector" && p.found_by == "boot sector") it->second = p;
            return;
        }
        for (auto& t : table) {
            if (t.scheme == "NONE") continue;
            if (t.offset == p.offset) { p.in_table = true; p.table_index = t.index; }
            else if (p.offset < t.offset + t.length && t.offset < p.offset + p.length) p.overlaps_table = true;
        }
        found.emplace(p.offset, p);
    };

    auto check = [&](const uint8_t* s, uint64_t pos) {
        ByteView v(s, 512);
        std::string ev;
        if (v.equals(3, "NTFS    ", 8) && v.u16le(510) == 0xAA55) {
            NtfsBoot b;
            try { b = parse_ntfs_boot(s, 512); } catch (const ParseError&) { return; }
            uint64_t len = b.total_sectors * b.bytes_per_sector;
            // Primary at `pos`, or backup at the volume's last sector.
            if (ntfs_ok(disk, pos, b, ev)) {
                add({pos, len + b.bytes_per_sector, FsKind::NTFS, "", "boot sector", false, 0, false, false, ev});
            } else if (pos >= len && ntfs_ok(disk, pos - len, b, ev)) {
                add({pos - len, len + b.bytes_per_sector, FsKind::NTFS, "", "backup boot sector", false, 0, false, false, ev});
            }
            return;
        }
        if (v.equals(3, "EXFAT   ", 8)) {
            ExfatBoot b;
            try { b = parse_exfat_boot(s, 512); } catch (const ParseError&) { return; }
            uint64_t len = b.volume_sectors * b.bytes_per_sector;
            const uint64_t back = 12ull * b.bytes_per_sector;
            const std::string ev_ok = "exFAT boot region checksum valid; FAT signature found";
            if (pos >= back && same_sector(disk, pos - back, s)) {
                // This is the backup region (sector 12) of a volume whose main region is intact.
                if (exfat_region_ok(disk, pos - back, b) && exfat_fat_ok(disk, pos - back, b))
                    add({pos - back, len, FsKind::ExFAT, "", "boot sector", false, 0, false, false, ev_ok});
            } else if (exfat_region_ok(disk, pos, b) && exfat_fat_ok(disk, pos, b)) {
                add({pos, len, FsKind::ExFAT, "", "boot sector", false, 0, false, false, ev_ok});
            } else if (pos >= back && exfat_region_ok(disk, pos, b) && exfat_fat_ok(disk, pos - back, b)) {
                // Main boot region destroyed; only the backup survives.
                add({pos - back, len, FsKind::ExFAT, "", "backup boot sector", false, 0, false, false,
                     "backup boot region checksum valid; FAT signature found"});
            }
            return;
        }
        if (v.u16le(510) != 0xAA55 || (s[0] != 0xEB && s[0] != 0xE9)) return;
        Fat32Boot b;
        try { b = parse_fat_boot(s, 512); } catch (const ParseError&) { return; }
        uint8_t media = s[21];
        if (!(media == 0xF0 || media >= 0xF8)) return;
        uint64_t len = b.total_sectors * b.bytes_per_sector;
        FsKind k = b.fat_bits == 32 ? FsKind::FAT32 : b.fat_bits == 16 ? FsKind::FAT16 : FsKind::FAT12;
        const uint64_t back = 6ull * b.bytes_per_sector;
        if (b.fat_bits == 32 && pos >= back && same_sector(disk, pos - back, s)) {
            // Backup boot sector (sector 6) of a volume whose primary is intact.
            if (fat_ok(disk, pos - back, b, media, ev)) add({pos - back, len, k, b.label, "boot sector", false, 0, false, false, ev});
        } else if (fat_ok(disk, pos, b, media, ev)) {
            add({pos, len, k, b.label, "boot sector", false, 0, false, false, ev});
        } else if (b.fat_bits == 32 && pos >= back && fat_ok(disk, pos - back, b, media, ev)) {
            // Primary destroyed; only the backup at sector 6 survives.
            add({pos - back, len, k, b.label, "backup boot sector", false, 0, false, false, ev});
        }
    };

    std::vector<uint8_t> buf(4u << 20);
    for (uint64_t pos = start; pos < end;) {
        if (progress && !progress(pos - start, end - start)) { if (cancelled) *cancelled = true; break; }
        size_t n = size_t(std::min<uint64_t>(buf.size(), end - pos));
        n = n / 512 * 512;
        if (n == 0) break;
        IoResult r = disk.read_at(pos, buf.data(), n);
        if (r.status == IoStatus::DeviceGone) throw IoError(r.status, pos, r.os_error, "device removed");
        if (r.status == IoStatus::Ok && r.bytes == n) {
            for (size_t o = 0; o < n; o += 512) {
                const uint8_t* s = buf.data() + o;
                if (s[510] == 0x55 && s[511] == 0xAA) check(s, pos + o);
            }
        } else {
            // Unreadable area: check sector by sector, skipping bad ones.
            for (size_t o = 0; o < n; o += 512) {
                uint8_t s[512];
                if (read_at(disk, pos + o, s, 512) && s[510] == 0x55 && s[511] == 0xAA) check(s, pos + o);
            }
        }
        pos += n;
    }
    if (progress && !(cancelled && *cancelled)) progress(end - start, end - start);
    std::vector<LostPartition> out;
    for (auto& kv : found) out.push_back(kv.second);
    // Labels for NTFS/exFAT come from a Quick Scan of the volume; not read here.
    return out;
}

} // namespace arsh
