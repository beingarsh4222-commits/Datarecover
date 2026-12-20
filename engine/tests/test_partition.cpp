#include "fs/exfat.hpp"
#include "fs/fat32.hpp"
#include "fs/ntfs.hpp"
#include "fs/partition.hpp"
#include "fs_common.hpp"

using namespace arsh;
using namespace th;

TEST(Partition, GptDiskEnumerated) {
    auto dev = mem(load_afx("gpt_disk.afx"));
    auto parts = read_partitions(*dev);
    auto rows = manifest("gpt_disk.afx", "partition");
    ASSERT_EQ(parts.size(), rows.size());
    for (size_t i = 0; i < parts.size(); ++i) {
        EXPECT_EQ(parts[i].scheme, "GPT");
        EXPECT_EQ(parts[i].offset, std::stoull(rows[i].f[3]));
        EXPECT_EQ(parts[i].length, std::stoull(rows[i].f[4]));
        EXPECT_STREQ(fs_name(parts[i].fs), rows[i].f[5].c_str());
        EXPECT_EQ(parts[i].gpt_name, rows[i].f[6]);
        EXPECT_EQ(parts[i].offset % 4096, 0u) << "partition should be 4K aligned";
    }
}

TEST(Partition, MbrDiskEnumeratedAndScannedThroughPartition) {
    auto dev = mem(load_afx("mbr_disk.afx"));
    auto parts = read_partitions(*dev);
    ASSERT_EQ(parts.size(), 1u);
    EXPECT_EQ(parts[0].scheme, "MBR");
    EXPECT_EQ(parts[0].mbr_type, 0x07);
    EXPECT_EQ(parts[0].fs, FsKind::NTFS);
    SubDevice vol(dev, parts[0].offset, parts[0].length);
    FsScanResult r = scan_ntfs(vol, nullptr);
    check_fs_fixture("ntfs.afx", vol, r);
}

TEST(Partition, GptPartitionsScannedThroughSubDevice) {
    auto dev = mem(load_afx("gpt_disk.afx"));
    auto parts = read_partitions(*dev);
    ASSERT_EQ(parts.size(), 2u);
    SubDevice fat(dev, parts[0].offset, parts[0].length);
    check_fs_fixture("fat32.afx", fat, scan_fat32(fat, nullptr));
    SubDevice ex(dev, parts[1].offset, parts[1].length);
    check_fs_fixture("exfat.afx", ex, scan_exfat(ex, nullptr));
}

TEST(Partition, UnpartitionedVolumeDetected) {
    auto dev = mem(load_afx("exfat.afx"));
    auto parts = read_partitions(*dev);
    ASSERT_EQ(parts.size(), 1u);
    EXPECT_EQ(parts[0].scheme, "NONE");
    EXPECT_EQ(parts[0].fs, FsKind::ExFAT);
}

TEST(Partition, CorruptGptFallsBackWithWarning) {
    auto img = load_afx("gpt_disk.afx");
    std::fill(img.begin() + 512, img.begin() + 1024, 0); // destroy GPT header
    auto dev = mem(img);
    std::vector<std::string> w;
    auto parts = read_partitions(*dev, &w);
    EXPECT_TRUE(parts.empty());
    EXPECT_FALSE(w.empty());
}

TEST(Partition, PartitionBeyondDiskEndIsDropped) {
    std::vector<uint8_t> img(1 << 20, 0);
    img[510] = 0x55; img[511] = 0xAA;
    img[446 + 4] = 0x07;
    uint32_t lba = 0x7FFFFFFF, cnt = 100;
    std::memcpy(&img[446 + 8], &lba, 4);
    std::memcpy(&img[446 + 12], &cnt, 4);
    auto dev = mem(img);
    std::vector<std::string> w;
    EXPECT_TRUE(read_partitions(*dev, &w).empty());
    EXPECT_FALSE(w.empty());
}

TEST(Partition, RandomGarbageNeverCrashes) {
    std::mt19937 rng(5);
    for (int i = 0; i < 200; ++i) {
        std::vector<uint8_t> img(64 * 1024);
        for (auto& b : img) b = uint8_t(rng());
        img[510] = 0x55; img[511] = 0xAA;
        if (i % 2) { img[446 + 4] = 0xEE; std::memcpy(&img[512], "EFI PART", 8); }
        auto dev = mem(img);
        read_partitions(*dev);
        detect_filesystem(*dev, 0);
    }
    SUCCEED();
}
