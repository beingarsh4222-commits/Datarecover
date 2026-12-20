#include "carve/carver.hpp"
#include "helpers.hpp"

using namespace arsh;
using namespace th;

namespace {
std::vector<CarvedFile> run_carve(BlockDevice& dev, CarveOptions o = {}, CarveStats* st = nullptr) {
    std::vector<CarvedFile> out;
    CarveStats s = carve(dev, o, nullptr, [&](const CarvedFile& c) { out.push_back(c); });
    if (st) *st = s;
    return out;
}
const CarvedFile* at(const std::vector<CarvedFile>& v, uint64_t off) {
    for (auto& c : v) if (c.offset == off) return &c;
    return nullptr;
}
} // namespace

TEST(Carver, FindsEveryContiguousFileWithExactBoundaries) {
    auto dev = mem(load_afx("carve.afx"));
    CarveOptions o;
    o.include_text = true;
    auto found = run_carve(*dev, o);
    auto rows = manifest("carve.afx", "carve");
    ASSERT_GT(rows.size(), 20u);
    for (auto& r : rows) {
        if (r.f[6] != "ok" && r.f[6] != "duplicate") continue;
        uint64_t off = std::stoull(r.f[3]), len = std::stoull(r.f[4]);
        SCOPED_TRACE(r.f[2] + " @" + r.f[3]);
        const CarvedFile* c = at(found, off);
        ASSERT_NE(c, nullptr) << "not carved";
        EXPECT_EQ(c->length, len);
        std::string want = r.f[2] == "tif" ? "tif" : r.f[2];
        EXPECT_STREQ(type_ext(c->type), want.c_str());
        if (r.f[2] != "txt") {
            EXPECT_EQ(c->validation.verdict, Verification::StructureValid) << c->validation.note;
            EXPECT_FALSE(c->validation.fragmented);
        }
        EXPECT_EQ(c->sha256, r.f[5]);
    }
}

TEST(Carver, DuplicatesDetected) {
    auto dev = mem(load_afx("carve.afx"));
    auto found = run_carve(*dev);
    for (auto& r : manifest("carve.afx", "carve")) {
        if (r.f[6] != "duplicate") continue;
        const CarvedFile* c = at(found, std::stoull(r.f[3]));
        ASSERT_NE(c, nullptr);
        EXPECT_GE(c->duplicate_of, 1);
    }
}

TEST(Carver, CorruptAndFragmentedFilesMarkedUncertain) {
    auto dev = mem(load_afx("carve.afx"));
    auto found = run_carve(*dev);
    int checked = 0;
    for (auto& r : manifest("carve.afx", "carve")) {
        if (r.f[6] != "corrupt" && r.f[6] != "fragmented") continue;
        const CarvedFile* c = at(found, std::stoull(r.f[3]));
        ASSERT_NE(c, nullptr) << r.f[6];
        EXPECT_NE(c->validation.verdict, Verification::StructureValid) << r.f[6];
        EXPECT_TRUE(c->validation.fragmented) << r.f[6];
        EXPECT_LE(c->validation.confidence, 40);
        EXPECT_NE(c->sha256, r.f[5]) << "a fragmented carve must not equal the original";
        ++checked;
    }
    EXPECT_EQ(checked, 2);
}

TEST(Carver, TypeFilterRespected) {
    auto dev = mem(load_afx("carve.afx"));
    CarveOptions o;
    o.types = {FileType::PNG};
    auto found = run_carve(*dev, o);
    ASSERT_FALSE(found.empty());
    for (auto& c : found) EXPECT_EQ(c.type, FileType::PNG);
}

TEST(Carver, OfficeFilterScansContainers) {
    auto dev = mem(load_afx("carve.afx"));
    CarveOptions o;
    o.types = {FileType::DOCX, FileType::DOC};
    auto found = run_carve(*dev, o);
    bool docx = false, doc = false;
    for (auto& c : found) { docx |= c.type == FileType::DOCX; doc |= c.type == FileType::DOC; }
    EXPECT_TRUE(docx);
    EXPECT_TRUE(doc);
}

TEST(Carver, ReadErrorsSkippedAndCounted) {
    auto f = std::make_shared<FaultDevice>(mem(load_afx("carve.afx")));
    auto rows = manifest("carve.afx", "carve");
    uint64_t png_off = 0;
    for (auto& r : rows) if (r.f[2] == "png" && r.f[6] == "ok") png_off = std::stoull(r.f[3]);
    // A bad sector in an empty area and one inside the PNG.
    f->bad_sectors = {2, png_off / 512 + 1};
    CarveStats st;
    auto found = run_carve(*f, {}, &st);
    EXPECT_GE(st.unreadable_sectors, 1u);
    const CarvedFile* c = at(found, png_off);
    if (c) EXPECT_NE(c->validation.verdict, Verification::StructureValid);
    // Other files are still found.
    EXPECT_GT(found.size(), 15u);
}

TEST(Carver, InterruptedScanResumesWithoutLosingFiles) {
    auto dev = mem(load_afx("carve.afx"));
    auto full = run_carve(*dev);
    // Stop half way through.
    std::vector<CarvedFile> part1;
    uint64_t half = dev->size() / 2;
    CarveOptions o;
    o.chunk = 64 * 1024;
    CarveStats s1 = carve(*dev, o, [&](uint64_t done, uint64_t) { return done < half; },
                          [&](const CarvedFile& c) { part1.push_back(c); });
    EXPECT_TRUE(s1.cancelled);
    EXPECT_LT(s1.next_offset, dev->size());
    std::vector<CarvedFile> part2;
    o.start = s1.next_offset;
    CarveStats s2 = carve(*dev, o, nullptr, [&](const CarvedFile& c) { part2.push_back(c); });
    EXPECT_FALSE(s2.cancelled);
    std::set<uint64_t> offs;
    for (auto& c : part1) offs.insert(c.offset);
    for (auto& c : part2) offs.insert(c.offset);
    for (auto& c : full) EXPECT_TRUE(offs.count(c.offset)) << "missing after resume: " << c.offset;
}

TEST(Carver, DeviceRemovalThrows) {
    auto f = std::make_shared<FaultDevice>(mem(load_afx("carve.afx")));
    f->gone_after = 5;
    EXPECT_THROW(run_carve(*f), IoError);
}

TEST(Carver, NeverReportsFilesInBlankMedia) {
    auto dev = mem(std::vector<uint8_t>(8 << 20, 0));
    CarveOptions o;
    o.include_text = true;
    EXPECT_TRUE(run_carve(*dev, o).empty());
}
