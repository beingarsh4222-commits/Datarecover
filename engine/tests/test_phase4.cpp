// Phase 4: image decoding checks. Damage that keeps the file structure (and
// even its checksums) intact must still be caught by decoding the image data.
#include "carve/formats.hpp"
#include "carve/source.hpp"
#include "common/crc32.hpp"
#include "fs_common.hpp"

using namespace arsh;
using namespace th;

namespace {
Validation check(FileType t, const std::vector<uint8_t>& d) {
    MemorySource ms(d.data(), d.size());
    return validate_file(t, ms, d.size());
}
size_t find(const std::vector<uint8_t>& d, const std::string& n, size_t from = 0) {
    auto it = std::search(d.begin() + std::ptrdiff_t(from), d.end(), n.begin(), n.end());
    return it == d.end() ? std::string::npos : size_t(it - d.begin());
}
// Start of JPEG entropy-coded data (after the SOS segment).
size_t jpeg_scan_start(const std::vector<uint8_t>& d) {
    for (size_t p = 2; p + 4 < d.size();) {
        if (d[p] != 0xFF) return std::string::npos;
        uint8_t m = d[p + 1];
        size_t l = size_t(d[p + 2] << 8 | d[p + 3]);
        if (m == 0xDA) return p + 2 + l;
        p += 2 + l;
    }
    return std::string::npos;
}
} // namespace

TEST(ImageDecode, IntactImagesFullyDecoded) {
    for (const char* f : {"sample.jpg", "sample.png", "sample.gif"}) {
        auto d = read_file(fixture_path(f));
        Validation v = check(type_from_extension(f), d);
        EXPECT_EQ(v.verdict, Verification::StructureValid) << f << ": " << v.note;
        EXPECT_NE(v.note.find("decoded"), std::string::npos) << f << ": " << v.note;
        EXPECT_EQ(v.length, d.size()) << f;
    }
    auto prog = read_file(fixture_path("sample.jpg2"));
    Validation v = check(FileType::JPG, prog);
    EXPECT_EQ(v.verdict, Verification::StructureValid);
    EXPECT_NE(v.note.find("progressive"), std::string::npos) << v.note;
}

TEST(ImageDecode, JpegWithZeroedScanDataIsCorrupted) {
    // Zeros inside the entropy-coded data keep every marker intact: only decoding notices.
    auto d = read_file(fixture_path("sample.jpg"));
    size_t sc = jpeg_scan_start(d);
    ASSERT_NE(sc, std::string::npos);
    size_t mid = sc + (d.size() - sc) / 3;
    std::fill(d.begin() + std::ptrdiff_t(mid), d.begin() + std::ptrdiff_t(mid + 1024), uint8_t(0));
    Validation v = check(FileType::JPG, d);
    EXPECT_EQ(v.verdict, Verification::Corrupted) << v.note;
    EXPECT_NE(v.note.find("JPEG image data"), std::string::npos);
}

TEST(ImageDecode, JpegCutShortAndPatchedWithEoiIsCorrupted) {
    auto d = read_file(fixture_path("sample.jpg"));
    size_t sc = jpeg_scan_start(d);
    d.resize(sc + (d.size() - sc) / 2);
    d.push_back(0xFF); d.push_back(0xD9);
    EXPECT_EQ(check(FileType::JPG, d).verdict, Verification::Corrupted);
}

TEST(ImageDecode, PngWithDamagedImageDataButValidCrcIsCorrupted) {
    auto d = read_file(fixture_path("sample.png"));
    size_t idat = find(d, "IDAT");
    ASSERT_NE(idat, std::string::npos);
    uint32_t len = uint32_t(d[idat - 4]) << 24 | uint32_t(d[idat - 3]) << 16 | uint32_t(d[idat - 2]) << 8 | d[idat - 1];
    // Zero the second half of the IDAT payload and write a matching CRC: CRC checks pass.
    std::fill(d.begin() + std::ptrdiff_t(idat + 4 + len / 2), d.begin() + std::ptrdiff_t(idat + 4 + len), uint8_t(0));
    uint32_t c = crc32(&d[idat], 4 + len);
    d[idat + 4 + len] = uint8_t(c >> 24); d[idat + 5 + len] = uint8_t(c >> 16);
    d[idat + 6 + len] = uint8_t(c >> 8); d[idat + 7 + len] = uint8_t(c);
    Validation v = check(FileType::PNG, d);
    EXPECT_EQ(v.verdict, Verification::Corrupted) << v.note;
    EXPECT_NE(v.note.find("PNG image data"), std::string::npos) << v.note;
}

TEST(ImageDecode, GifWithDamagedLzwDataIsCorrupted) {
    auto d = read_file(fixture_path("sample.gif"));
    // First image descriptor, then the LZW data sub-blocks.
    size_t p = 13 + ((d[10] & 0x80) ? 3u * (1u << ((d[10] & 7) + 1)) : 0u);
    while (d[p] == 0x21) { p += 2; while (d[p]) p += 1u + d[p]; ++p; }
    ASSERT_EQ(d[p], 0x2C);
    size_t data = p + 10 + ((d[p + 9] & 0x80) ? 3u * (1u << ((d[p + 9] & 7) + 1)) : 0u) + 1;
    // Keep the sub-block lengths; fill the payload of the first block with 0xFF (invalid codes).
    size_t blk = d[data];
    std::fill(d.begin() + std::ptrdiff_t(data + 1), d.begin() + std::ptrdiff_t(data + 1 + blk), uint8_t(0xFF));
    Validation v = check(FileType::GIF, d);
    EXPECT_EQ(v.verdict, Verification::Corrupted) << v.note;
}

TEST(ImageDecode, FuzzedImagesNeverCrash) {
    std::mt19937 rng(4242);
    for (const char* f : {"sample.jpg", "sample.jpg2", "sample.png", "sample.gif"}) {
        const auto orig = read_file(fixture_path(f));
        for (int i = 0; i < 1500; ++i) {
            auto d = orig;
            int flips = 1 + int(rng() % 6);
            for (int k = 0; k < flips; ++k) d[rng() % d.size()] = uint8_t(rng());
            if (rng() % 5 == 0) d.resize(rng() % d.size() + 1);
            Validation v = check(type_from_extension(f), d);
            EXPECT_LE(v.length, d.size());
        }
    }
}
