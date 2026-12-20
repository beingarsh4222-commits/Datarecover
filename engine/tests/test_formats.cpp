#include "carve/formats.hpp"
#include "helpers.hpp"

using namespace arsh;
using namespace th;

namespace {
struct Case { const char* sample; FileType claimed; FileType expect; };
const Case kCases[] = {
    {"jpg", FileType::JPG, FileType::JPG},   {"jpg2", FileType::JPG, FileType::JPG}, {"png", FileType::PNG, FileType::PNG},
    {"gif", FileType::GIF, FileType::GIF},   {"bmp", FileType::BMP, FileType::BMP},  {"tif", FileType::TIFF, FileType::TIFF},
    {"pdf", FileType::PDF, FileType::PDF},   {"doc", FileType::Unknown, FileType::DOC}, {"xls", FileType::Unknown, FileType::XLS},
    {"docx", FileType::Unknown, FileType::DOCX}, {"xlsx", FileType::Unknown, FileType::XLSX}, {"pptx", FileType::Unknown, FileType::PPTX},
    {"zip", FileType::Unknown, FileType::ZIP}, {"rar", FileType::RAR, FileType::RAR}, {"rar4", FileType::RAR, FileType::RAR},
    {"7z", FileType::SEVENZ, FileType::SEVENZ}, {"mp4", FileType::Unknown, FileType::MP4}, {"mov", FileType::Unknown, FileType::MOV},
    {"avi", FileType::AVI, FileType::AVI},   {"mkv", FileType::MKV, FileType::MKV}, {"mp3", FileType::MP3, FileType::MP3},
    {"wav", FileType::WAV, FileType::WAV},
};
} // namespace

class FormatSample : public ::testing::TestWithParam<Case> {};

TEST_P(FormatSample, StructureValidAndExactLength) {
    const Case& c = GetParam();
    auto data = read_file(fixture_path(std::string("sample.") + c.sample));
    ASSERT_FALSE(data.empty());
    // Append unrelated trailing bytes: the validator must find the real end.
    auto padded = data;
    for (int i = 0; i < 3000; ++i) padded.push_back(uint8_t(i * 7 + 3));
    MemorySource src(padded.data(), padded.size());
    Validation v = validate_file(c.claimed, src, padded.size());
    EXPECT_EQ(v.verdict, Verification::StructureValid) << v.note;
    EXPECT_EQ(v.type, c.expect);
    EXPECT_EQ(v.length, data.size());
    EXPECT_GE(v.confidence, 60);
}

TEST_P(FormatSample, TruncatedCopyIsNotStructureValid) {
    const Case& c = GetParam();
    auto data = read_file(fixture_path(std::string("sample.") + c.sample));
    data.resize(data.size() * 2 / 3);
    MemorySource src(data.data(), data.size());
    Validation v = validate_file(c.claimed, src, data.size());
    EXPECT_NE(v.verdict, Verification::StructureValid) << c.sample;
}

TEST_P(FormatSample, RandomMutationsNeverCrash) {
    const Case& c = GetParam();
    auto clean = read_file(fixture_path(std::string("sample.") + c.sample));
    std::mt19937 rng(uint32_t(clean.size()));
    for (int i = 0; i < 150; ++i) {
        auto d = clean;
        int n = 1 + int(rng() % 16);
        for (int k = 0; k < n; ++k) d[rng() % d.size()] = uint8_t(rng());
        if (i % 5 == 0) d.resize(rng() % d.size() + 1);
        MemorySource src(d.data(), d.size());
        Validation v = validate_file(FileType::Unknown, src, d.size());
        EXPECT_LE(v.length, d.size());
    }
}

INSTANTIATE_TEST_SUITE_P(AllFormats, FormatSample, ::testing::ValuesIn(kCases),
                         [](const auto& info) { return std::string(info.param.sample); });

TEST(Formats, TextValidatedWithoutClaimingStructure) {
    auto data = read_file(fixture_path("sample.txt"));
    MemorySource src(data.data(), data.size());
    Validation v = validate_file(FileType::TXT, src, data.size());
    EXPECT_EQ(v.verdict, Verification::NoValidator);
    EXPECT_EQ(v.length, data.size());
    EXPECT_LE(v.confidence, 40);
}

TEST(Formats, WrongTypeIsMismatch) {
    auto png = read_file(fixture_path("sample.png"));
    MemorySource src(png.data(), png.size());
    Validation v = validate_file(FileType::JPG, src, png.size());
    EXPECT_EQ(v.verdict, Verification::Mismatch);
    EXPECT_NE(v.note.find("PNG"), std::string::npos);
}

TEST(Formats, PngCrcErrorFlaggedAsFragmented) {
    auto png = read_file(fixture_path("sample.png"));
    size_t idat = 0;
    for (size_t i = 0; i + 4 < png.size(); ++i) if (std::memcmp(&png[i], "IDAT", 4) == 0) { idat = i; break; }
    png[idat + 40] ^= 0xFF;
    MemorySource src(png.data(), png.size());
    Validation v = validate_file(FileType::PNG, src, png.size());
    EXPECT_EQ(v.verdict, Verification::Truncated);
    EXPECT_TRUE(v.fragmented);
    EXPECT_NE(v.note.find("CRC"), std::string::npos);
}

TEST(Formats, ZeroFilledIsMismatchNotRecoverable) {
    std::vector<uint8_t> z(8192, 0);
    MemorySource src(z.data(), z.size());
    EXPECT_EQ(validate_file(FileType::PDF, src, z.size()).verdict, Verification::Mismatch);
}

TEST(Formats, ExtensionMapping) {
    EXPECT_EQ(type_from_extension("a.JPEG"), FileType::JPG);
    EXPECT_EQ(type_from_extension("report.docx"), FileType::DOCX);
    EXPECT_EQ(type_from_extension("x.7z"), FileType::SEVENZ);
    EXPECT_EQ(type_from_extension("noext"), FileType::Unknown);
    EXPECT_STREQ(type_ext(FileType::MKV), "mkv");
}
