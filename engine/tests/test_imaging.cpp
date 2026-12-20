#include "imaging/imager.hpp"
#include "fs/fat32.hpp"
#include "fs_common.hpp"
#include "platform/fileio.hpp"

using namespace arsh;
using namespace th;

TEST(Imaging, SectorImageMatchesSourceAndHash) {
    auto img = load_afx("fat32.afx");
    auto dev = mem(img);
    TempDir out;
    ImageOptions o;
    o.block_size = 256 * 1024;
    ImageResult r = create_image(*dev, out.file("disk.img"), o, nullptr);
    ASSERT_EQ(r.status, ImageStatus::Completed) << r.error;
    EXPECT_EQ(r.sha256, sha(img));
    EXPECT_EQ(read_file(out.file("disk.img")), img);
    ImageVerify v = verify_image(out.file("disk.img"), nullptr);
    EXPECT_TRUE(v.ok) << v.error;
}

TEST(Imaging, RecoveryFromImageWorks) {
    auto dev = mem(load_afx("fat32.afx"));
    TempDir out;
    ASSERT_EQ(create_image(*dev, out.file("disk.img"), {}, nullptr).status, ImageStatus::Completed);
    auto from_image = open_read_only(out.file("disk.img"));
    FsScanResult r = scan_fat32(*from_image, nullptr);
    check_fs_fixture("fat32.afx", *from_image, r);
}

TEST(Imaging, BadSectorsZeroFilledAndLogged) {
    auto img = load_afx("fat32.afx");
    auto f = std::make_shared<FaultDevice>(mem(img));
    f->bad_sectors = {100, 101, 5000};
    TempDir out;
    ImageOptions o;
    o.block_size = 64 * 1024;
    ImageResult r = create_image(*f, out.file("bad.img"), o, nullptr);
    ASSERT_EQ(r.status, ImageStatus::Completed) << r.error;
    EXPECT_EQ(r.bad_bytes, 3u * 512);
    ASSERT_EQ(r.bad_ranges.size(), 2u);
    EXPECT_EQ(r.bad_ranges[0].offset, 100u * 512);
    EXPECT_EQ(r.bad_ranges[0].length, 1024u);
    auto got = read_file(out.file("bad.img"));
    auto expect = img;
    std::fill(expect.begin() + 100 * 512, expect.begin() + 102 * 512, 0);
    std::fill(expect.begin() + 5000 * 512, expect.begin() + 5001 * 512, 0);
    EXPECT_EQ(got, expect);
    auto log = read_file(r.log_path);
    std::string ls(log.begin(), log.end());
    EXPECT_NE(ls.find("bad sector range: offset 51200 length 1024"), std::string::npos);
}

TEST(Imaging, PauseAndResumeProducesIdenticalImage) {
    auto img = load_afx("fat32.afx");
    auto dev = mem(img);
    TempDir out;
    ImageOptions o;
    o.block_size = 128 * 1024;
    o.checkpoint_mb = 1;
    uint64_t stop_at = img.size() / 3;
    ImageResult p = create_image(*dev, out.file("r.img"), o, [&](uint64_t d, uint64_t) { return d < stop_at; });
    ASSERT_EQ(p.status, ImageStatus::Paused);
    EXPECT_LT(p.bytes_done, img.size());
    ImageResult q = create_image(*dev, out.file("r.img"), o, nullptr);
    ASSERT_EQ(q.status, ImageStatus::Completed) << q.error;
    EXPECT_EQ(q.sha256, sha(img));
    EXPECT_EQ(read_file(out.file("r.img")), img);
}

TEST(Imaging, DeviceRemovalIsResumable) {
    auto img = load_afx("fat32.afx");
    auto base = mem(img);
    auto f = std::make_shared<FaultDevice>(base);
    f->gone_after = 40;
    TempDir out;
    ImageOptions o;
    o.block_size = 128 * 1024;
    ImageResult a = create_image(*f, out.file("u.img"), o, nullptr);
    ASSERT_EQ(a.status, ImageStatus::DeviceRemoved);
    // Device reconnected.
    ImageResult b = create_image(*base, out.file("u.img"), o, nullptr);
    ASSERT_EQ(b.status, ImageStatus::Completed) << b.error;
    EXPECT_EQ(b.sha256, sha(img));
}

TEST(Imaging, RefusesToOverwriteExistingImage) {
    auto dev = mem(std::vector<uint8_t>(1 << 20, 7));
    TempDir out;
    write_file(out.file("x.img"), {1, 2, 3});
    ImageOptions o;
    o.resume = false;
    ImageResult r = create_image(*dev, out.file("x.img"), o, nullptr);
    EXPECT_EQ(r.status, ImageStatus::Failed);
    EXPECT_EQ(read_file(out.file("x.img")), (std::vector<uint8_t>{1, 2, 3}));
}

TEST(Imaging, TamperedImageFailsVerification) {
    auto dev = mem(load_afx("exfat.afx"));
    TempDir out;
    ASSERT_EQ(create_image(*dev, out.file("t.img"), {}, nullptr).status, ImageStatus::Completed);
    auto bytes = read_file(out.file("t.img"));
    bytes[123456] ^= 1;
    remove_file(out.file("t.img"));
    write_file(out.file("t.img"), bytes);
    ImageVerify v = verify_image(out.file("t.img"), nullptr);
    EXPECT_FALSE(v.ok);
    EXPECT_NE(v.error.find("mismatch"), std::string::npos);
}

TEST(Imaging, ResumeMapForDifferentSourceRejected) {
    auto dev = mem(std::vector<uint8_t>(1 << 20, 7));
    TempDir out;
    ImageOptions o;
    o.block_size = 64 * 1024;
    ASSERT_EQ(create_image(*dev, out.file("m.img"), o, [](uint64_t d, uint64_t) { return d < 200000; }).status, ImageStatus::Paused);
    auto other = mem(std::vector<uint8_t>(2 << 20, 9));
    ImageResult r = create_image(*other, out.file("m.img"), o, nullptr);
    EXPECT_EQ(r.status, ImageStatus::Failed);
    EXPECT_NE(r.error.find("different source"), std::string::npos);
}
