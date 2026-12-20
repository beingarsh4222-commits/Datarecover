#include "fs/ntfs.hpp"
#include "fs/fat32.hpp"
#include "fs_common.hpp"
#include "platform/fileio.hpp"

using namespace arsh;
using namespace th;

TEST(Recovery, DeletedFileWrittenVerifiedAndHashed) {
    auto dev = mem(load_afx("ntfs.afx"));
    FsScanResult r = scan_ntfs(*dev, nullptr);
    const FsEntry* e = find_entry(r, "\\Docs\\Quarterly report.pdf", true);
    ASSERT_NE(e, nullptr);
    TempDir out;
    RecoverResult rr = recover_entry(*dev, *e, out.str(), e->name, nullptr);
    ASSERT_TRUE(rr.ok) << rr.error;
    EXPECT_TRUE(rr.hash_verified);
    EXPECT_EQ(rr.verdict, Verification::StructureValid);
    std::string expect;
    for (auto& m : manifest("ntfs.afx", "file")) if (m.f[2] == "\\Docs\\Quarterly report.pdf") expect = m.f[5];
    EXPECT_EQ(rr.sha256, expect);
    EXPECT_EQ(sha(read_file(rr.output_path)), expect);
    EXPECT_FALSE(file_exists(rr.output_path + ".arshpart"));
}

TEST(Recovery, NeverOverwritesExistingFiles) {
    auto dev = mem(load_afx("fat32.afx"));
    FsScanResult r = scan_fat32(*dev, nullptr);
    const FsEntry* e = find_entry(r, "\\Photos\\Holiday Photo 2024.jpg", true);
    ASSERT_NE(e, nullptr);
    TempDir out;
    std::vector<uint8_t> sentinel = {'k', 'e', 'e', 'p'};
    write_file(out.file(e->name), sentinel);
    RecoverResult a = recover_entry(*dev, *e, out.str(), e->name, nullptr);
    RecoverResult b = recover_entry(*dev, *e, out.str(), e->name, nullptr);
    ASSERT_TRUE(a.ok && b.ok);
    EXPECT_EQ(read_file(out.file(e->name)), sentinel) << "existing file was modified";
    EXPECT_NE(a.output_path, b.output_path);
    EXPECT_NE(a.output_path.find("(1)"), std::string::npos);
    EXPECT_NE(b.output_path.find("(2)"), std::string::npos);
    EXPECT_EQ(a.sha256, b.sha256);
}

TEST(Recovery, UnreadableSectorsZeroFilledAndReported) {
    auto base = mem(load_afx("ntfs.afx"));
    FsScanResult r = scan_ntfs(*base, nullptr);
    const FsEntry* e = find_entry(r, "\\big.bin", true);
    ASSERT_NE(e, nullptr);
    auto f = std::make_shared<FaultDevice>(base);
    f->bad_sectors = {e->extents[0].offset / 512 + 3};
    TempDir out;
    RecoverResult rr = recover_entry(*f, *e, out.str(), "big.bin", nullptr);
    ASSERT_TRUE(rr.ok) << rr.error;
    EXPECT_EQ(rr.unreadable_bytes, 512u);
    EXPECT_NE(rr.note.find("zero-filled"), std::string::npos);
}

TEST(Recovery, SourceRemovalAbortsAndLeavesNoPartialFile) {
    auto base = mem(load_afx("ntfs.afx"));
    FsScanResult r = scan_ntfs(*base, nullptr);
    const FsEntry* e = find_entry(r, "\\big.bin", true);
    auto f = std::make_shared<FaultDevice>(base);
    f->gone_after = 0;
    TempDir out;
    RecoverResult rr = recover_entry(*f, *e, out.str(), "big.bin", nullptr);
    EXPECT_FALSE(rr.ok);
    EXPECT_TRUE(std::filesystem::is_empty(out.p));
}

TEST(Recovery, CancellationRemovesTemporaryFile) {
    auto dev = mem(load_afx("ntfs.afx"));
    FsScanResult r = scan_ntfs(*dev, nullptr);
    const FsEntry* e = find_entry(r, "\\big.bin", true);
    TempDir out;
    RecoverResult rr = recover_entry(*dev, *e, out.str(), "big.bin", [](uint64_t, uint64_t) { return false; });
    EXPECT_FALSE(rr.ok);
    EXPECT_EQ(rr.error, "cancelled");
    EXPECT_TRUE(std::filesystem::is_empty(out.p));
}

TEST(Recovery, CarvedRangeRecovered) {
    auto dev = mem(load_afx("carve.afx"));
    auto rows = manifest("carve.afx", "carve");
    TempDir out;
    for (auto& m : rows) {
        if (m.f[6] != "ok") continue;
        RecoverResult rr = recover_range(*dev, std::stoull(m.f[3]), std::stoull(m.f[4]), type_from_ext_token(m.f[2]), out.str(),
                                         "carved." + m.f[2], nullptr);
        ASSERT_TRUE(rr.ok) << m.f[2] << rr.error;
        EXPECT_EQ(rr.sha256, m.f[5]);
        if (m.f[2] != "txt") EXPECT_EQ(rr.verdict, Verification::StructureValid) << m.f[2] << " " << rr.note;
    }
}

TEST(Recovery, RangeOutsideDeviceRejected) {
    auto dev = mem(std::vector<uint8_t>(4096, 1));
    TempDir out;
    EXPECT_FALSE(recover_range(*dev, 4000, 200, FileType::Unknown, out.str(), "x.bin", nullptr).ok);
    EXPECT_FALSE(recover_range(*dev, UINT64_MAX - 10, 100, FileType::Unknown, out.str(), "x.bin", nullptr).ok);
}

TEST(Recovery, DestinationValidation) {
    TempDir out;
    std::string detail;
    EXPECT_EQ(check_destination(fixture_path("carve.afx"), false, -1, out.str(), &detail), DestCheck::Ok);
    EXPECT_EQ(check_destination(fixture_path("carve.afx"), false, -1, out.file("missing"), &detail), DestCheck::NotFound);
}

TEST(Recovery, UniquePathAndSanitizing) {
    TempDir out;
    write_file(out.file("a.txt"), {1});
    write_file(out.file("a (1).txt"), {1});
    EXPECT_EQ(unique_path(out.str(), "a.txt"), out.file("a (2).txt"));
    EXPECT_EQ(unique_path(out.str(), "b.txt"), out.file("b.txt"));
}
