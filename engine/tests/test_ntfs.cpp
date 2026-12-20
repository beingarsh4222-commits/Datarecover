#include "fs/ntfs.hpp"
#include "fs_common.hpp"

using namespace arsh;
using namespace th;

TEST(Ntfs, BootSectorParsed) {
    auto img = load_afx("ntfs.afx");
    NtfsBoot b = parse_ntfs_boot(img.data(), 512);
    EXPECT_EQ(b.bytes_per_sector, 512u);
    EXPECT_EQ(b.cluster_size, 4096u);
    EXPECT_EQ(b.record_size, 1024u);
    EXPECT_GT(b.total_clusters, 0u);
}

TEST(Ntfs, LiveAndDeletedFilesRecoveredByteExact) {
    auto dev = mem(load_afx("ntfs.afx"));
    FsScanResult r = scan_ntfs(*dev, nullptr);
    EXPECT_EQ(r.kind, FsKind::NTFS);
    check_fs_fixture("ntfs.afx", *dev, r);
}

TEST(Ntfs, DeletedDirectoryReconstructed) {
    auto dev = mem(load_afx("ntfs.afx"));
    FsScanResult r = scan_ntfs(*dev, nullptr);
    bool dir_found = false;
    for (auto& e : r.entries)
        if (e.is_dir && e.path == "\\Archive\\old" && e.deleted) dir_found = true;
    EXPECT_TRUE(dir_found);
    const FsEntry* f = find_entry(r, "\\Archive\\old\\legacy.doc", true);
    ASSERT_NE(f, nullptr);
    EXPECT_FALSE(f->orphan);
}

TEST(Ntfs, ResidentDataHandled) {
    auto dev = mem(load_afx("ntfs.afx"));
    FsScanResult r = scan_ntfs(*dev, nullptr);
    const FsEntry* e = find_entry(r, "\\notes.txt", true);
    ASSERT_NE(e, nullptr);
    EXPECT_TRUE(e->resident);
    EXPECT_EQ(e->resident_data.size(), e->size);
}

TEST(Ntfs, NonResidentDataRunsMapped) {
    auto dev = mem(load_afx("ntfs.afx"));
    FsScanResult r = scan_ntfs(*dev, nullptr);
    const FsEntry* e = find_entry(r, "\\big.bin", true);
    ASSERT_NE(e, nullptr);
    ASSERT_FALSE(e->extents.empty());
    uint64_t covered = 0;
    for (auto& x : e->extents) { covered += x.length; EXPECT_EQ(x.offset % 4096, 0u); }
    EXPECT_GE(covered, e->size);
    EXPECT_FALSE(e->alloc_conflict);
}

TEST(Ntfs, DeepVerificationOfDeletedFiles) {
    auto dev = mem(load_afx("ntfs.afx"));
    FsScanResult r = scan_ntfs(*dev, nullptr);
    const FsEntry* jpg = find_entry(r, "\\Photos\\Holiday Photo 2024.jpg", true);
    const FsEntry* pdf = find_entry(r, "\\Docs\\Quarterly report.pdf", true);
    ASSERT_TRUE(jpg && pdf);
    EXPECT_EQ(verify_entry(*dev, *jpg, true).verdict, Verification::StructureValid);
    EXPECT_EQ(verify_entry(*dev, *pdf, true).verdict, Verification::StructureValid);
}

TEST(Ntfs, TrimmedDataDetectedAsZeroed) {
    auto img = load_afx("ntfs.afx");
    auto dev = mem(img);
    FsScanResult r = scan_ntfs(*dev, nullptr);
    const FsEntry* e = find_entry(r, "\\big.bin", true);
    ASSERT_NE(e, nullptr);
    // Simulate SSD TRIM: the deleted file's clusters now read as zeros.
    for (auto& x : e->extents) std::fill(dev->data().begin() + x.offset, dev->data().begin() + x.offset + x.length, 0);
    VerifyResult v = verify_entry(*dev, *e, false);
    EXPECT_EQ(v.verdict, Verification::Zeroed);
}

TEST(Ntfs, OverwrittenDataDetectedAsMismatch) {
    auto dev = mem(load_afx("ntfs.afx"));
    FsScanResult r = scan_ntfs(*dev, nullptr);
    const FsEntry* e = find_entry(r, "\\Photos\\Holiday Photo 2024.jpg", true);
    ASSERT_NE(e, nullptr);
    for (auto& x : e->extents) std::fill(dev->data().begin() + x.offset, dev->data().begin() + x.offset + x.length, 0x41);
    EXPECT_EQ(verify_entry(*dev, *e, false).verdict, Verification::Mismatch);
}

TEST(Ntfs, DamagedPrimaryBootUsesBackup) {
    auto img = load_afx("ntfs.afx");
    std::fill(img.begin(), img.begin() + 512, 0);
    auto dev = mem(img);
    FsScanResult r = scan_ntfs(*dev, nullptr);
    EXPECT_FALSE(r.warnings.empty());
    check_fs_fixture("ntfs.afx", *dev, r);
}

TEST(Ntfs, TornMftRecordSkippedNotFatal) {
    auto img = load_afx("ntfs.afx");
    NtfsBoot b = parse_ntfs_boot(img.data(), 512);
    // Break the update sequence of MFT records 20..40.
    for (int rec = 20; rec < 40; ++rec) {
        uint64_t off = b.mft_lcn * b.cluster_size + uint64_t(rec) * b.record_size;
        img[off + 510] ^= 0x55;
    }
    auto dev = mem(img);
    FsScanResult r = scan_ntfs(*dev, nullptr);
    bool warned = false;
    for (auto& w : r.warnings) if (w.find("fixup") != std::string::npos) warned = true;
    EXPECT_TRUE(warned);
}

TEST(Ntfs, MalformedRunListsRejected) {
    const uint8_t bad1[] = {0x31, 0x10, 0x00, 0x00, 0x10, 0x00};          // LCN 0x100000 > volume
    const uint8_t bad2[] = {0x9F, 0x01};                                  // length size 15
    const uint8_t bad3[] = {0x11, 0x01, 0x80, 0x00};                      // negative LCN
    EXPECT_THROW(ntfs_decode_runs(bad1, sizeof bad1, 0, 1000), ParseError);
    EXPECT_THROW(ntfs_decode_runs(bad2, sizeof bad2, 0, 1000), ParseError);
    EXPECT_THROW(ntfs_decode_runs(bad3, sizeof bad3, 0, 1000), ParseError);
    const uint8_t ok[] = {0x11, 0x04, 0x10, 0x01, 0x02, 0x11, 0x03, 0x05, 0x00};
    auto runs = ntfs_decode_runs(ok, sizeof ok, 0, 1000);
    ASSERT_EQ(runs.size(), 3u);
    EXPECT_EQ(runs[0].lcn, 16u);
    EXPECT_TRUE(runs[1].sparse);
    EXPECT_EQ(runs[2].lcn, 21u);
    EXPECT_EQ(runs[2].vcn, 6u);
}

TEST(Ntfs, FuzzedMftNeverCrashes) {
    auto clean = load_afx("ntfs.afx");
    NtfsBoot b = parse_ntfs_boot(clean.data(), 512);
    uint64_t mft = b.mft_lcn * b.cluster_size;
    std::mt19937 rng(1234);
    for (int iter = 0; iter < 60; ++iter) {
        auto img = clean;
        for (int k = 0; k < 400; ++k) {
            uint64_t rec = 16 + rng() % 48;
            uint64_t off = mft + rec * b.record_size + 0x38 + rng() % (b.record_size - 0x40);
            if ((off % 512) >= 510) continue; // keep fixups intact so attributes get parsed
            img[off] = uint8_t(rng());
        }
        auto dev = mem(img);
        try { scan_ntfs(*dev, nullptr); } catch (const ParseError&) {}
    }
    SUCCEED();
}

TEST(Ntfs, CancellationHonoured) {
    auto dev = mem(load_afx("ntfs.afx"));
    FsScanResult r = scan_ntfs(*dev, [](uint64_t, uint64_t) { return false; });
    EXPECT_TRUE(r.cancelled);
}

TEST(Ntfs, DeviceRemovalAbortsScan) {
    auto f = std::make_shared<FaultDevice>(mem(load_afx("ntfs.afx")));
    f->gone_after = 20;
    EXPECT_THROW(scan_ntfs(*f, nullptr), IoError);
}
