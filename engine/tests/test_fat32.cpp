#include "fs/fat32.hpp"
#include "fs_common.hpp"

using namespace arsh;
using namespace th;

TEST(Fat32, BootSectorParsed) {
    auto img = load_afx("fat32.afx");
    Fat32Boot b = parse_fat32_boot(img.data(), 512);
    EXPECT_EQ(b.cluster_size, 4096u);
    EXPECT_EQ(b.label, "ARSHFAT");
    EXPECT_GE(b.root_cluster, 2u);
}

TEST(Fat32, LiveAndDeletedFilesRecoveredByteExact) {
    auto dev = mem(load_afx("fat32.afx"));
    FsScanResult r = scan_fat32(*dev, nullptr);
    EXPECT_EQ(r.kind, FsKind::FAT32);
    check_fs_fixture("fat32.afx", *dev, r);
}

TEST(Fat32, DeletedLongFileNameRestored) {
    auto dev = mem(load_afx("fat32.afx"));
    FsScanResult r = scan_fat32(*dev, nullptr);
    const FsEntry* e = find_entry(r, "\\Photos\\Holiday Photo 2024.jpg", true);
    ASSERT_NE(e, nullptr);
    EXPECT_TRUE(e->deleted);
    EXPECT_TRUE(e->assumed_contiguous);
}

TEST(Fat32, LfnChecksum) {
    const uint8_t n[11] = {'H', 'O', 'L', 'I', 'D', 'A', '~', '1', 'J', 'P', 'G'};
    uint8_t c = fat_lfn_checksum(n);
    uint8_t ref = 0;
    for (int i = 0; i < 11; ++i) ref = uint8_t(((ref & 1) ? 0x80 : 0) + (ref >> 1) + n[i]);
    EXPECT_EQ(c, ref);
}

TEST(Fat32, DamagedPrimaryBootUsesBackup) {
    auto img = load_afx("fat32.afx");
    std::fill(img.begin(), img.begin() + 512, 0);
    auto dev = mem(img);
    FsScanResult r = scan_fat32(*dev, nullptr);
    EXPECT_FALSE(r.warnings.empty());
    check_fs_fixture("fat32.afx", *dev, r);
}

TEST(Fat32, ReusedClustersFlaggedAsConflict) {
    auto img = load_afx("fat32.afx");
    Fat32Boot b = parse_fat32_boot(img.data(), 512);
    auto dev0 = mem(img);
    FsScanResult r0 = scan_fat32(*dev0, nullptr);
    const FsEntry* e = find_fat_deleted(r0, "\\big.bin");
    ASSERT_NE(e, nullptr);
    // Mark the deleted file's first cluster as allocated (a new file took it).
    uint64_t cl = (e->extents[0].offset - b.data_offset) / b.cluster_size + 2;
    uint32_t eoc = 0x0FFFFFFF;
    std::memcpy(img.data() + b.fat_offset + cl * 4, &eoc, 4);
    auto dev = mem(img);
    FsScanResult r = scan_fat32(*dev, nullptr);
    const FsEntry* e2 = find_fat_deleted(r, "\\big.bin");
    ASSERT_NE(e2, nullptr);
    EXPECT_TRUE(e2->alloc_conflict);
    EXPECT_LE(verify_entry(*dev, *e2, false).confidence, 30);
}

TEST(Fat32, CircularChainTerminates) {
    auto img = load_afx("fat32.afx");
    Fat32Boot b = parse_fat32_boot(img.data(), 512);
    // Root directory cluster points to itself via a two-cluster loop.
    uint32_t root = b.root_cluster, other = root + 1;
    std::memcpy(img.data() + b.fat_offset + uint64_t(root) * 4, &other, 4);
    std::memcpy(img.data() + b.fat_offset + uint64_t(other) * 4, &root, 4);
    auto dev = mem(img);
    FsScanResult r = scan_fat32(*dev, nullptr);
    bool warned = false;
    for (auto& w : r.warnings) if (w.find("root") != std::string::npos) warned = true;
    EXPECT_TRUE(warned);
}

TEST(Fat32, FuzzedDirectoriesNeverCrash) {
    auto clean = load_afx("fat32.afx");
    Fat32Boot b = parse_fat32_boot(clean.data(), 512);
    std::mt19937 rng(99);
    for (int iter = 0; iter < 60; ++iter) {
        auto img = clean;
        for (int k = 0; k < 300; ++k) img[b.data_offset + rng() % (64 * 1024)] = uint8_t(rng());
        for (int k = 0; k < 50; ++k) img[b.fat_offset + rng() % 4096] = uint8_t(rng());
        auto dev = mem(img);
        try { scan_fat32(*dev, nullptr); } catch (const ParseError&) {}
    }
    SUCCEED();
}

TEST(Fat32, RejectsGarbageBoot) {
    std::vector<uint8_t> s(512, 0xAB);
    EXPECT_THROW(parse_fat32_boot(s.data(), s.size()), ParseError);
}
