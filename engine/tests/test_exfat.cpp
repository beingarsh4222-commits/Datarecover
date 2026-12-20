#include "fs/exfat.hpp"
#include "fs_common.hpp"

using namespace arsh;
using namespace th;

TEST(Exfat, BootRegionParsedAndChecksumValid) {
    auto img = load_afx("exfat.afx");
    ExfatBoot b = parse_exfat_boot(img.data(), 512);
    EXPECT_EQ(b.cluster_size, 4096u);
    EXPECT_TRUE(exfat_boot_checksum_ok(img.data(), 12 * 512, b.bytes_per_sector));
}

TEST(Exfat, LiveAndDeletedFilesRecoveredByteExact) {
    auto dev = mem(load_afx("exfat.afx"));
    FsScanResult r = scan_exfat(*dev, nullptr);
    EXPECT_EQ(r.kind, FsKind::ExFAT);
    EXPECT_EQ(r.label, "ARSHEXFAT");
    check_fs_fixture("exfat.afx", *dev, r);
}

TEST(Exfat, EntrySetChecksumsValidForLiveSets) {
    auto dev = mem(load_afx("exfat.afx"));
    FsScanResult r = scan_exfat(*dev, nullptr);
    for (auto& e : r.entries)
        if (!e.deleted) EXPECT_EQ(e.note.find("checksum mismatch"), std::string::npos) << e.path;
}

TEST(Exfat, DamagedMainBootRegionUsesBackup) {
    auto img = load_afx("exfat.afx");
    img[120] ^= 0xFF; // inside main boot sector -> checksum mismatch
    auto dev = mem(img);
    FsScanResult r = scan_exfat(*dev, nullptr);
    bool backup = false;
    for (auto& w : r.warnings) if (w.find("backup") != std::string::npos) backup = true;
    EXPECT_TRUE(backup);
    check_fs_fixture("exfat.afx", *dev, r);
}

TEST(Exfat, BothBootRegionsDamagedFailsCleanly) {
    auto img = load_afx("exfat.afx");
    std::fill(img.begin(), img.begin() + 24 * 512, 0);
    auto dev = mem(img);
    EXPECT_THROW(scan_exfat(*dev, nullptr), ParseError);
}

TEST(Exfat, FuzzedDirectoriesNeverCrash) {
    auto clean = load_afx("exfat.afx");
    ExfatBoot b = parse_exfat_boot(clean.data(), 512);
    std::mt19937 rng(7);
    for (int iter = 0; iter < 60; ++iter) {
        auto img = clean;
        for (int k = 0; k < 300; ++k) img[b.heap_offset + rng() % (128 * 1024)] = uint8_t(rng());
        auto dev = mem(img);
        try { scan_exfat(*dev, nullptr); } catch (const ParseError&) {}
    }
    SUCCEED();
}
