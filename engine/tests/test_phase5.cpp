// Phase 5: ext4 / ext2 (real kernel-written and kernel-deleted fixtures), plus
// HFS+, APFS and ReFS modules.
#include "fs/ext4.hpp"
#include "fs/partition.hpp"
#include "fs_common.hpp"

using namespace arsh;
using namespace th;

namespace {
// Journal blocks of an ext4 volume (inode 8), as byte ranges.
std::vector<Extent> journal_extents(const std::vector<uint8_t>& img) {
    auto dev = mem(img);
    Ext4Super s = parse_ext4_super(img.data() + 1024, 1024);
    // Inode 8 is in group 0's inode table.
    uint64_t gdt = uint64_t(s.first_data_block + 1) * s.block_size;
    uint64_t it = uint64_t(img[gdt + 8]) | uint64_t(img[gdt + 9]) << 8 | uint64_t(img[gdt + 10]) << 16 | uint64_t(img[gdt + 11]) << 24;
    const uint8_t* ino = img.data() + it * s.block_size + 7 * s.inode_size;
    std::vector<Extent> out;
    uint16_t n = uint16_t(ino[0x28 + 2] | ino[0x28 + 3] << 8);
    for (uint16_t i = 0; i < n; ++i) {
        const uint8_t* e = ino + 0x28 + 12 + 12 * i;
        uint16_t len = uint16_t(e[4] | e[5] << 8);
        uint64_t p = uint64_t(e[8] | e[9] << 8 | e[10] << 16 | uint32_t(e[11]) << 24) | uint64_t(e[6] | e[7] << 8) << 32;
        out.push_back({p * s.block_size, uint64_t(len) * s.block_size, false});
    }
    return out;
}
} // namespace

TEST(Ext4, SuperblockAndDetection) {
    auto img = load_afx("ext4.afx");
    Ext4Super s = parse_ext4_super(img.data() + 1024, 1024);
    EXPECT_EQ(s.block_size, 4096u);
    EXPECT_EQ(s.label, "ARSHEXT4");
    EXPECT_NE(s.journal_inode, 0u);
    auto dev = mem(img);
    EXPECT_EQ(detect_filesystem(*dev, 0), FsKind::Ext4);
    EXPECT_EQ(detect_filesystem(*mem(load_afx("ext2.afx")), 0), FsKind::Ext4);
}

TEST(Ext4, LiveAndKernelDeletedFilesRecoveredByteExact) {
    auto dev = mem(load_afx("ext4.afx"));
    FsScanResult r = scan_ext4(*dev, nullptr);
    EXPECT_EQ(r.kind, FsKind::Ext4);
    int deleted = 0;
    for (auto& row : manifest("ext4.afx", "file")) {
        const FsEntry* e = find_entry(r, row.f[2], row.f[3] == "1");
        ASSERT_NE(e, nullptr) << row.f[2];
        EXPECT_EQ(e->deleted, row.f[3] == "1") << row.f[2];
        EXPECT_EQ(std::to_string(e->size), row.f[4]) << row.f[2];
        EXPECT_EQ(sha(read_entry(*dev, *e)), row.f[5]) << row.f[2];
        if (e->deleted) { ++deleted; EXPECT_NE(e->note.find("journal"), std::string::npos) << e->note; }
    }
    EXPECT_EQ(deleted, 5);
}

TEST(Ext4, DeletedFileVerifiesAndRecovers) {
    auto dev = mem(load_afx("ext4.afx"));
    FsScanResult r = scan_ext4(*dev, nullptr);
    const FsEntry* e = find_entry(r, "\\Archive\\old\\backup.zip", true);
    ASSERT_NE(e, nullptr);
    VerifyResult v = verify_entry(*dev, *e, true);
    EXPECT_EQ(v.status, RecoveryStatus::Verified) << v.basis;
    TempDir out;
    RecoverResult rr = recover_entry(*dev, *e, out.str(), e->name, nullptr);
    ASSERT_TRUE(rr.ok) << rr.error;
    EXPECT_EQ(rr.status, RecoveryStatus::Verified);
}

TEST(Ext4, SparseFileHolesReadAsZeros) {
    auto dev = mem(load_afx("ext4.afx"));
    FsScanResult r = scan_ext4(*dev, nullptr);
    const FsEntry* e = find_entry(r, "\\Docs\\sparse.img", false);
    ASSERT_NE(e, nullptr);
    int sparse = 0;
    for (auto& x : e->extents) if (x.sparse) ++sparse;
    EXPECT_GE(sparse, 1);
    VerifyResult v = verify_entry(*dev, *e, true);
    EXPECT_GT(v.avail.sparse, 0u) << "holes are legitimately empty, not lost data";
}

TEST(Ext4, WithoutJournalDeletedFilesAreNotInvented) {
    auto img = load_afx("ext4.afx");
    for (auto& x : journal_extents(img)) std::fill(img.begin() + std::ptrdiff_t(x.offset), img.begin() + std::ptrdiff_t(x.offset + x.length), uint8_t(0));
    auto dev = mem(img);
    FsScanResult r = scan_ext4(*dev, nullptr);
    for (auto& e : r.entries) {
        if (!e.deleted || e.is_dir) continue;
        // Kernel deletion cleared size and block list; without the journal nothing can be read back.
        EXPECT_TRUE(e.extents.empty()) << e.path;
        VerifyResult v = verify_entry(*dev, e, true);
        EXPECT_NE(v.status, RecoveryStatus::Verified) << e.path;
    }
    // Live files are unaffected.
    for (auto& row : manifest("ext4.afx", "file")) {
        if (row.f[3] == "1") continue;
        const FsEntry* e = find_entry(r, row.f[2], false);
        ASSERT_NE(e, nullptr);
        EXPECT_EQ(sha(read_entry(*dev, *e)), row.f[5]);
    }
}

TEST(Ext4, Ext2BlockMapsReadByteExact) {
    auto dev = mem(load_afx("ext2.afx"));
    FsScanResult r = scan_ext4(*dev, nullptr);
    int live = 0;
    for (auto& row : manifest("ext2.afx", "file")) {
        if (row.f[3] == "1") continue; // ext2 has no journal: kernel-deleted files are gone
        const FsEntry* e = find_entry(r, row.f[2], false);
        ASSERT_NE(e, nullptr) << row.f[2];
        EXPECT_EQ(sha(read_entry(*dev, *e)), row.f[5]) << row.f[2];
        ++live;
    }
    EXPECT_GE(live, 5);
}

TEST(Ext4, ReusedBlocksFlaggedAsConflict) {
    auto img = load_afx("ext4.afx");
    auto dev0 = mem(img);
    FsScanResult r0 = scan_ext4(*dev0, nullptr);
    const FsEntry* e = find_entry(r0, "\\big.bin", true);
    ASSERT_NE(e, nullptr);
    // Mark big.bin's first block as allocated again in the block bitmap (as if another file took it).
    Ext4Super s = parse_ext4_super(img.data() + 1024, 1024);
    uint64_t gdt = uint64_t(s.first_data_block + 1) * s.block_size;
    uint64_t bb = uint64_t(img[gdt]) | uint64_t(img[gdt + 1]) << 8 | uint64_t(img[gdt + 2]) << 16 | uint64_t(img[gdt + 3]) << 24;
    uint64_t blk = e->extents[0].offset / s.block_size;
    img[bb * s.block_size + blk / 8] |= uint8_t(1u << (blk % 8));
    auto dev = mem(img);
    FsScanResult r = scan_ext4(*dev, nullptr);
    const FsEntry* e2 = find_entry(r, "\\big.bin", true);
    ASSERT_NE(e2, nullptr);
    EXPECT_TRUE(e2->alloc_conflict);
}

TEST(Ext4, FuzzedMetadataNeverCrashes) {
    const auto orig = load_afx("ext4.afx");
    std::mt19937 rng(77);
    for (int i = 0; i < 60; ++i) {
        auto img = orig;
        for (int k = 0; k < 400; ++k) img[1024 + rng() % (3u << 20)] = uint8_t(rng()); // superblock, GDT, inode tables, dirs, journal
        auto dev = mem(img);
        try {
            FsScanResult r = scan_ext4(*dev, nullptr);
            for (auto& e : r.entries) if (!e.is_dir && e.size < (4u << 20)) { ExtentSource src(*dev, e); src.set_tolerant(true); std::vector<uint8_t> b(size_t(e.size)); if (e.size) src.read(0, b.data(), b.size()); }
        } catch (const ParseError&) {
        }
    }
}

// ------------------------------------------------------------ HFS+
#include "fs/hfsplus.hpp"

TEST(HfsPlus, HeaderAndDetection) {
    auto img = load_afx("hfsplus.afx");
    HfsVolume v = parse_hfsplus_header(img.data() + 1024, 512);
    EXPECT_EQ(v.block_size, 4096u);
    EXPECT_FALSE(v.hfsx);
    EXPECT_EQ(detect_filesystem(*mem(img), 0), FsKind::HFSPlus);
}

TEST(HfsPlus, LiveFilesIncludingOverflowExtentsByteExact) {
    auto dev = mem(load_afx("hfsplus.afx"));
    FsScanResult r = scan_hfsplus(*dev, nullptr);
    EXPECT_EQ(r.kind, FsKind::HFSPlus);
    EXPECT_EQ(r.label, "ARSHHFS");
    for (auto& row : manifest("hfsplus.afx", "file")) {
        if (row.f[3] == "1") continue;
        const FsEntry* e = find_entry(r, row.f[2], false);
        ASSERT_NE(e, nullptr) << row.f[2];
        EXPECT_FALSE(e->deleted);
        EXPECT_EQ(std::to_string(e->size), row.f[4]);
        EXPECT_EQ(sha(read_entry(*dev, *e)), row.f[5]) << row.f[2];
    }
    const FsEntry* frag = find_entry(r, "\\frag.bin", false);
    ASSERT_NE(frag, nullptr);
    EXPECT_EQ(frag->extents.size(), 10u) << "8 extents in the catalog + 2 from the extents overflow file";
}

TEST(HfsPlus, DeletedRecordsFromNodeSlackAreHonest) {
    auto dev = mem(load_afx("hfsplus.afx"));
    FsScanResult r = scan_hfsplus(*dev, nullptr);
    int exact = 0, name_only = 0;
    for (auto& row : manifest("hfsplus.afx", "file")) {
        if (row.f[3] != "1") continue;
        const FsEntry* e = find_entry(r, row.f[2], true);
        if (!e) continue; // record completely overwritten by the node compaction: nothing to report
        EXPECT_TRUE(e->deleted);
        if (e->extents.empty()) {
            ++name_only;
            VerifyResult v = verify_entry(*dev, *e, true);
            EXPECT_EQ(v.status, RecoveryStatus::MetadataOnly) << e->path;
        } else {
            EXPECT_EQ(sha(read_entry(*dev, *e)), row.f[5]) << e->path;
            EXPECT_EQ(verify_entry(*dev, *e, true).status, RecoveryStatus::Verified) << e->path;
            ++exact;
        }
    }
    EXPECT_GE(exact, 1);
    EXPECT_GE(name_only, 1);
}

TEST(HfsPlus, AlternateHeaderUsedWhenPrimaryDestroyed) {
    auto img = load_afx("hfsplus.afx");
    std::fill(img.begin() + 1024, img.begin() + 1536, uint8_t(0));
    auto dev = mem(img);
    FsScanResult r = scan_hfsplus(*dev, nullptr);
    EXPECT_NE(find_entry(r, "\\Docs\\Letter.docx", false), nullptr);
    ASSERT_FALSE(r.warnings.empty());
}

TEST(HfsPlus, FuzzedCatalogNeverCrashes) {
    const auto orig = load_afx("hfsplus.afx");
    std::mt19937 rng(1904);
    for (int i = 0; i < 80; ++i) {
        auto img = orig;
        for (int k = 0; k < 300; ++k) img[1024 + rng() % (3u << 20)] = uint8_t(rng());
        auto dev = mem(img);
        try {
            FsScanResult r = scan_hfsplus(*dev, nullptr);
            for (auto& e : r.entries)
                if (!e.is_dir && e.size < (2u << 20)) { ExtentSource src(*dev, e); src.set_tolerant(true); std::vector<uint8_t> b(size_t(e.size)); if (e.size) src.read(0, b.data(), b.size()); }
        } catch (const ParseError&) {
        }
    }
}

// ------------------------------------------------------------ APFS / ReFS (identification only)
#include "fs/apfs_refs.hpp"

namespace {
// Builds a small APFS container image following Apple's "APFS Reference" layout:
// a container superblock (NXSB) and volume superblocks (APSB), each with a
// valid Fletcher-64 checksum. (No APFS creation tool can run in this environment.)
void apfs_seal(uint8_t* b, size_t len) {
    uint64_t c = apfs_fletcher64(b, len);
    for (int i = 0; i < 8; ++i) b[i] = uint8_t(c >> (8 * i));
}
std::vector<uint8_t> apfs_image(bool corrupt_second = false) {
    const uint32_t bs = 4096;
    std::vector<uint8_t> img(64 * bs, 0);
    auto put32 = [&](size_t o, uint32_t v) { for (int i = 0; i < 4; ++i) img[o + i] = uint8_t(v >> (8 * i)); };
    auto put64 = [&](size_t o, uint64_t v) { for (int i = 0; i < 8; ++i) img[o + i] = uint8_t(v >> (8 * i)); };
    put64(8, 1); put64(16, 5); put32(24, 0x80000001); // oid, xid, type NX_SUPERBLOCK (physical)
    std::memcpy(&img[32], "NXSB", 4);
    put32(36, bs); put64(40, 64); put32(180, 100);
    put64(184, 1026); put64(192, 1027);                 // two volume OIDs
    apfs_seal(img.data(), bs);
    auto vol = [&](uint32_t blk, const char* name, uint16_t role, bool encrypted, uint64_t files, uint8_t uuid) {
        size_t o = size_t(blk) * bs;
        put64(o + 8, 1026 + uuid); put64(o + 16, 7); put32(o + 24, 0x0D);
        std::memcpy(&img[o + 32], "APSB", 4);
        put64(o + 56, 0x1);                               // case-insensitive
        put64(o + 184, files);
        img[o + 240] = uuid;
        put64(o + 264, encrypted ? 0 : 0x1);
        std::memcpy(&img[o + 0x2C0], name, std::strlen(name));
        img[o + 0x3C4] = uint8_t(role); img[o + 0x3C5] = uint8_t(role >> 8);
        apfs_seal(&img[o], bs);
    };
    vol(20, "Macintosh HD", 0x0001, false, 1200, 1);
    vol(30, "Macintosh HD - Data", 0x0040, true, 48000, 2);
    if (corrupt_second) img[30 * bs + 600] ^= 0xFF;     // checksum no longer matches
    return img;
}
} // namespace

TEST(Apfs, ContainerAndVolumesIdentified) {
    auto img = apfs_image();
    auto dev = mem(img);
    EXPECT_EQ(detect_filesystem(*dev, 0), FsKind::APFS);
    ApfsContainerInfo c = read_apfs_container(*dev);
    EXPECT_EQ(c.declared_volumes, 2u);
    ASSERT_EQ(c.volumes.size(), 2u);
    EXPECT_EQ(c.volumes[0].name, "Macintosh HD");
    EXPECT_FALSE(c.volumes[0].encrypted);
    EXPECT_EQ(c.volumes[1].name, "Macintosh HD - Data");
    EXPECT_TRUE(c.volumes[1].encrypted);
    std::string d = describe_apfs(c);
    EXPECT_NE(d.find("encrypted (FileVault)"), std::string::npos);
    EXPECT_NE(d.find("Deep Scan"), std::string::npos);
}

TEST(Apfs, BadChecksumsAreRejected) {
    auto dev = mem(apfs_image(true));
    EXPECT_EQ(read_apfs_container(*dev).volumes.size(), 1u) << "a volume superblock with a wrong checksum is ignored";
    auto img = apfs_image();
    img[100] ^= 1; // container superblock damaged
    EXPECT_THROW(read_apfs_container(*mem(img)), ParseError);
}

TEST(Refs, BootSectorIdentified) {
    std::vector<uint8_t> img(1 << 20, 0);
    std::memcpy(&img[3], "ReFS", 4);
    std::memcpy(&img[16], "FSRS", 4);
    img[0x20] = 0x00; img[0x21] = 0x02;                // 512-byte sectors
    img[0x24] = 8;                                     // 4 KiB clusters
    img[0x28] = 3; img[0x29] = 14;
    auto dev = mem(img);
    EXPECT_EQ(detect_filesystem(*dev, 0), FsKind::ReFS);
    RefsInfo r = read_refs_boot(*dev);
    EXPECT_EQ(r.cluster_size, 4096u);
    EXPECT_NE(describe_refs(r).find("ReFS 3.14"), std::string::npos);
}
