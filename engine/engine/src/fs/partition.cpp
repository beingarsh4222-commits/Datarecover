#include "partition.hpp"
#include "fat32.hpp"
#include "../common/bytes.hpp"
#include <cstdio>
#include <cstring>

namespace arsh {

const char* fs_name(FsKind k) {
    switch (k) {
    case FsKind::NTFS: return "NTFS";
    case FsKind::FAT32: return "FAT32";
    case FsKind::ExFAT: return "exFAT";
    case FsKind::FAT16: return "FAT16";
    case FsKind::FAT12: return "FAT12";
    case FsKind::BitLocker: return "BitLocker";
    case FsKind::ReFS: return "ReFS";
    case FsKind::Ext4: return "ext4";
    case FsKind::HFSPlus: return "HFS+";
    case FsKind::APFS: return "APFS";
    default: return "Unknown";
    }
}

const char* verification_name(Verification v) {
    switch (v) {
    case Verification::NotChecked: return "NotChecked";
    case Verification::HeaderValid: return "HeaderValid";
    case Verification::StructureValid: return "StructureValid";
    case Verification::NoValidator: return "NoValidator";
    case Verification::Zeroed: return "Zeroed";
    case Verification::Mismatch: return "Mismatch";
    case Verification::Unreadable: return "Unreadable";
    case Verification::Unsupported: return "Unsupported";
    case Verification::Truncated: return "Truncated";
    case Verification::Corrupted: return "Corrupted";
    }
    return "NotChecked";
}

std::string guid_to_string(const uint8_t* g) {
    char b[40];
    std::snprintf(b, sizeof b, "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X", g[3], g[2], g[1],
                  g[0], g[5], g[4], g[7], g[6], g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
    return b;
}

FsKind detect_filesystem(BlockDevice& dev, uint64_t offset) {
    uint8_t s[512];
    if (!range_within(offset, 512, dev.size())) return FsKind::Unknown;
    IoResult r = dev.read_at(offset, s, 512);
    if (r.status != IoStatus::Ok || r.bytes != 512) return FsKind::Unknown;
    ByteView v(s, 512);
    if (v.equals(3, "NTFS    ", 8)) return FsKind::NTFS;
    if (v.equals(3, "EXFAT   ", 8)) return FsKind::ExFAT;
    if (v.equals(3, "-FVE-FS-", 8)) return FsKind::BitLocker;
    if (v.equals(3, "ReFS", 4)) return FsKind::ReFS;
    if (v.equals(32, "NXSB", 4)) return FsKind::APFS;
    if (v.u16le(510) != 0xAA55) {
        // ext2/3/4 and HFS+ keep their superblock / volume header at offset 1024.
        uint8_t sb[512];
        if (range_within(offset + 1024, 512, dev.size()) && dev.read_at(offset + 1024, sb, 512).status == IoStatus::Ok) {
            if (sb[0x38] == 0x53 && sb[0x39] == 0xEF) return FsKind::Ext4;
            if ((sb[0] == 'H' && sb[1] == '+') || (sb[0] == 'H' && sb[1] == 'X')) return FsKind::HFSPlus;
        }
        return FsKind::Unknown;
    }
    uint16_t bps = v.u16le(11);
    uint8_t spc = v.u8(13);
    if (!(bps == 512 || bps == 1024 || bps == 2048 || bps == 4096) || spc == 0 || !is_power_of_two(spc))
        return FsKind::Unknown;
    uint8_t media = v.u8(21);
    if (!(media == 0xF0 || media >= 0xF8) || v.u8(16) == 0 || v.u16le(14) == 0) return FsKind::Unknown;
    // The FAT variant comes from the BPB layout and cluster count, not the (optional) label text.
    try {
        Fat32Boot b = parse_fat_boot(s, 512);
        return b.fat_bits == 32 ? FsKind::FAT32 : b.fat_bits == 16 ? FsKind::FAT16 : FsKind::FAT12;
    } catch (const ParseError&) {
        return FsKind::Unknown;
    }
}

static const char* mbr_type_name(uint8_t t) {
    switch (t) {
    case 0x07: return "NTFS/exFAT (0x07)";
    case 0x0B: return "FAT32 CHS (0x0B)";
    case 0x0C: return "FAT32 LBA (0x0C)";
    case 0x0E: return "FAT16 LBA (0x0E)";
    case 0x06: return "FAT16 (0x06)";
    case 0x27: return "Windows Recovery (0x27)";
    case 0x83: return "Linux (0x83)";
    case 0xEE: return "GPT protective (0xEE)";
    default: return "Other";
    }
}

static std::string gpt_type_name(const std::string& g) {
    if (g == "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7") return "Basic data";
    if (g == "C12A7328-F81F-11D2-BA4B-00A0C93EC93B") return "EFI System";
    if (g == "E3C9E316-0B5C-4DB8-817D-F92DF00215AE") return "Microsoft Reserved";
    if (g == "DE94BBA4-06D1-4D40-A16A-BFD50179D6AC") return "Windows Recovery";
    if (g == "0FC63DAF-8483-4772-8E79-3D69D8477DE4") return "Linux filesystem";
    return "Other";
}

std::vector<PartitionInfo> read_partitions(BlockDevice& dev, std::vector<std::string>* warnings) {
    std::vector<PartitionInfo> out;
    auto warn = [&](const std::string& w) { if (warnings) warnings->push_back(w); };
    const uint32_t ss = dev.logical_sector_size();
    if (dev.size() < 512) return out;

    std::vector<uint8_t> mbr;
    try { mbr = read_bytes(dev, 0, 512); } catch (const IoError&) { warn("cannot read sector 0"); return out; }
    ByteView m(mbr);

    // A volume without a partition table (a "superfloppy" USB stick or a
    // volume image): a filesystem boot sector sits at offset 0.
    FsKind fs0 = detect_filesystem(dev, 0);
    if (fs0 != FsKind::Unknown) {
        PartitionInfo p;
        p.index = 0; p.scheme = "NONE"; p.offset = 0; p.length = dev.size();
        p.type_name = "Unpartitioned volume"; p.fs = fs0;
        out.push_back(p);
        return out;
    }
    if (m.u16le(510) != 0xAA55) { warn("no MBR signature"); return out; }

    bool gpt = false;
    for (int i = 0; i < 4; ++i) if (m.u8(446 + 16 * i + 4) == 0xEE) gpt = true;

    if (gpt) {
        try {
            auto hdr = read_bytes(dev, ss, 512);
            ByteView h(hdr);
            if (!h.equals(0, "EFI PART", 8)) throw ParseError("bad GPT signature");
            uint64_t ent_lba = h.u64le(72);
            uint32_t count = h.u32le(80);
            uint32_t esz = h.u32le(84);
            require(esz >= 128 && esz <= 4096 && count <= 1024, "GPT entry geometry");
            uint64_t tbl_bytes = checked_mul(count, esz, "gpt table");
            uint64_t tbl_off = checked_mul(ent_lba, ss, "gpt lba");
            require(range_within(tbl_off, tbl_bytes, dev.size()), "GPT table outside disk");
            auto tbl = read_bytes(dev, tbl_off, size_t(tbl_bytes));
            ByteView t(tbl);
            int idx = 1;
            for (uint32_t i = 0; i < count; ++i) {
                size_t base = size_t(i) * esz;
                static const uint8_t zero[16] = {};
                if (t.equals(base, zero, 16)) continue;
                uint64_t first = t.u64le(base + 32), last = t.u64le(base + 40);
                if (last < first) { warn("GPT entry with last < first"); continue; }
                PartitionInfo p;
                p.index = idx++;
                p.scheme = "GPT";
                p.gpt_type = guid_to_string(t.data() + base);
                p.type_name = gpt_type_name(p.gpt_type);
                p.offset = checked_mul(first, ss, "gpt first");
                p.length = checked_mul(last - first + 1, ss, "gpt len");
                p.gpt_name = utf16le_to_utf8(t.data() + base + 56, 36);
                while (!p.gpt_name.empty() && p.gpt_name.back() == '\0') p.gpt_name.pop_back();
                if (auto z = p.gpt_name.find('\0'); z != std::string::npos) p.gpt_name.resize(z);
                if (!range_within(p.offset, 1, dev.size())) { warn("GPT partition beyond disk end"); continue; }
                p.fs = detect_filesystem(dev, p.offset);
                out.push_back(p);
            }
            return out;
        } catch (const std::exception& e) {
            warn(std::string("GPT unreadable, falling back to MBR entries: ") + e.what());
        }
    }

    for (int i = 0; i < 4; ++i) {
        size_t b = 446 + 16 * i;
        uint8_t type = m.u8(b + 4);
        uint32_t lba = m.u32le(b + 8), cnt = m.u32le(b + 12);
        if (type == 0 || cnt == 0 || type == 0xEE) continue;
        if (type == 0x05 || type == 0x0F) { warn("extended partitions are not enumerated"); continue; }
        PartitionInfo p;
        p.index = i + 1;
        p.scheme = "MBR";
        p.mbr_type = type;
        p.type_name = mbr_type_name(type);
        p.offset = uint64_t(lba) * ss;
        p.length = uint64_t(cnt) * ss;
        if (!range_within(p.offset, 1, dev.size())) { warn("MBR partition beyond disk end"); continue; }
        p.fs = detect_filesystem(dev, p.offset);
        out.push_back(p);
    }
    return out;
}

} // namespace arsh
