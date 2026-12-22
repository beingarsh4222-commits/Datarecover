// Recovery-accuracy tests: content-level format checks (ZIP/OOXML CRC,
// PDF cross-references), DEFLATE decoding, and the measured availability
// statuses (VERIFIED, PARTIALLY_RECOVERABLE, CORRUPTED, ZERO_FILLED,
// METADATA_ONLY, UNRECOVERABLE).
#include "carve/formats.hpp"
#include "carve/source.hpp"
#include "common/crc32.hpp"
#include "common/inflate.hpp"
#include "fs_common.hpp"
#include "platform/fileio.hpp"
#include "recovery/recovery.hpp"

using namespace arsh;
using namespace th;

namespace {

Validation check(FileType t, const std::vector<uint8_t>& d) {
    MemorySource ms(d.data(), d.size());
    return validate_file(t, ms, d.size());
}

size_t find(const std::vector<uint8_t>& d, const std::string& needle, size_t from = 0) {
    auto it = std::search(d.begin() + std::ptrdiff_t(from), d.end(), needle.begin(), needle.end());
    return it == d.end() ? std::string::npos : size_t(it - d.begin());
}

// Offset of the compressed data of the local entry named `name`.
size_t zip_entry_data(const std::vector<uint8_t>& d, const std::string& name) {
    for (size_t p = 0; p + 30 < d.size(); ++p) {
        if (d[p] == 'P' && d[p + 1] == 'K' && d[p + 2] == 3 && d[p + 3] == 4) {
            uint16_t nlen = uint16_t(d[p + 26] | d[p + 27] << 8), xlen = uint16_t(d[p + 28] | d[p + 29] << 8);
            if (std::string(d.begin() + std::ptrdiff_t(p + 30), d.begin() + std::ptrdiff_t(p + 30 + nlen)) == name)
                return p + 30 + nlen + xlen;
        }
    }
    return std::string::npos;
}

// A one-file volume: data of `content` placed at offset 4096 of an 64 KiB device.
struct Vol {
    std::shared_ptr<MemoryDevice> dev;
    FsEntry e;
    Vol(const std::vector<uint8_t>& content, const std::string& name) {
        std::vector<uint8_t> img(64 * 1024 + content.size(), 0);
        std::copy(content.begin(), content.end(), img.begin() + 4096);
        dev = mem(img);
        e.name = name;
        e.deleted = true;
        e.size = content.size();
        uint64_t len = (content.size() + 4095) / 4096 * 4096;
        e.extents.push_back({4096, len, false});
    }
};

} // namespace

// ------------------------------------------------------------ DEFLATE

TEST(Inflate, StoredAndFixedBlocks) {
    // Stored block: BFINAL=1, BTYPE=00, LEN=3, NLEN=~3, "abc".
    const uint8_t stored[] = {0x01, 0x03, 0x00, 0xFC, 0xFF, 'a', 'b', 'c'};
    std::vector<uint8_t> out;
    ASSERT_EQ(inflate_raw(stored, sizeof stored, out, 100), InflateStatus::Ok);
    EXPECT_EQ(std::string(out.begin(), out.end()), "abc");
    // Fixed Huffman encoding of "a" (zlib -15 output).
    const uint8_t fixed[] = {0x4b, 0x04, 0x00};
    ASSERT_EQ(inflate_raw(fixed, sizeof fixed, out, 100), InflateStatus::Ok);
    EXPECT_EQ(std::string(out.begin(), out.end()), "a");
}

TEST(Inflate, RejectsBadAndTruncatedInputAndHonoursLimit) {
    std::vector<uint8_t> out;
    const uint8_t bad_type[] = {0x07};            // BTYPE=11 is reserved
    EXPECT_EQ(inflate_raw(bad_type, 1, out, 100), InflateStatus::BadData);
    const uint8_t cut[] = {0x01, 0x05, 0x00, 0xFA, 0xFF, 'a'}; // stored block claims 5 bytes, has 1
    EXPECT_EQ(inflate_raw(cut, sizeof cut, out, 100), InflateStatus::TruncatedInput);
    const uint8_t bad_nlen[] = {0x01, 0x03, 0x00, 0x00, 0x00, 'a', 'b', 'c'};
    EXPECT_EQ(inflate_raw(bad_nlen, sizeof bad_nlen, out, 100), InflateStatus::BadData);
    const uint8_t stored[] = {0x01, 0x03, 0x00, 0xFC, 0xFF, 'a', 'b', 'c'};
    EXPECT_EQ(inflate_raw(stored, sizeof stored, out, 2), InflateStatus::OutputLimit);
}

TEST(Inflate, DecodesEveryEntryOfTheSampleArchives) {
    for (const char* f : {"sample.docx", "sample.xlsx", "sample.pptx", "sample.zip"}) {
        auto d = read_file(fixture_path(f));
        Validation v = check(type_from_extension(f), d);
        EXPECT_EQ(v.verdict, Verification::StructureValid) << f << ": " << v.note;
        EXPECT_NE(v.note.find("CRC-32 verified"), std::string::npos) << f << ": " << v.note;
        EXPECT_EQ(v.confidence, 97) << f;
    }
}

// ------------------------------------------------------------ ZIP / OOXML content

TEST(ZipContent, DamagedEntryDataIsCorrupted) {
    auto d = read_file(fixture_path("sample.docx"));
    size_t at = zip_entry_data(d, "word/document.xml");
    ASSERT_NE(at, std::string::npos);
    d[at + 8] ^= 0x5A; // damage the compressed document body
    Validation v = check(FileType::DOCX, d);
    EXPECT_EQ(v.verdict, Verification::Corrupted) << v.note;
    EXPECT_NE(v.note.find("word/document.xml"), std::string::npos) << v.note;
    EXPECT_LE(v.confidence, 20);
}

TEST(ZipContent, ZeroedEntryDataIsCorrupted) {
    // A TRIM-erased cluster in the middle of an archive: headers survive, data is zeros.
    auto d = read_file(fixture_path("sample.xlsx"));
    size_t at = zip_entry_data(d, "xl/workbook.xml");
    ASSERT_NE(at, std::string::npos);
    for (size_t i = 0; i < 16 && at + i < d.size(); ++i) d[at + i] = 0;
    EXPECT_EQ(check(FileType::XLSX, d).verdict, Verification::Corrupted);
}

TEST(ZipContent, MissingRequiredOoxmlPartIsCorrupted) {
    auto d = read_file(fixture_path("sample.docx"));
    // Rename "_rels/.rels" in both headers: CRCs stay valid, the part is gone.
    size_t p = 0, n = 0;
    while ((p = find(d, "_rels/.rels", p)) != std::string::npos) { d[p + 10] = 'z'; ++p; ++n; }
    ASSERT_GE(n, 2u);
    Validation v = check(FileType::DOCX, d);
    EXPECT_EQ(v.verdict, Verification::Corrupted);
    EXPECT_NE(v.note.find("_rels/.rels"), std::string::npos) << v.note;
}

TEST(ZipContent, PlainZipWithIntactDataStaysValid) {
    auto d = read_file(fixture_path("sample.zip"));
    EXPECT_EQ(check(FileType::ZIP, d).verdict, Verification::StructureValid);
}

TEST(XmlCheck, BalancedAndUnbalanced) {
    auto x = [](const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); };
    EXPECT_TRUE(xml_well_formed(x("<?xml version=\"1.0\"?><a b=\"x>y\"><c/><d>t</d></a>")));
    EXPECT_FALSE(xml_well_formed(x("<a><b></a>")));
    EXPECT_FALSE(xml_well_formed(x("<a><b>")));   // cut off mid-document
    EXPECT_FALSE(xml_well_formed(x("plain text")));
}

// ------------------------------------------------------------ PDF cross-references

TEST(PdfContent, IntactXrefIsVerified) {
    auto d = read_file(fixture_path("sample.pdf"));
    Validation v = check(FileType::PDF, d);
    EXPECT_EQ(v.verdict, Verification::StructureValid) << v.note;
    EXPECT_NE(v.note.find("objects verified"), std::string::npos) << v.note;
}

TEST(PdfContent, ObjectMissingAtRecordedOffsetIsCorrupted) {
    auto d = read_file(fixture_path("sample.pdf"));
    size_t p = find(d, "3 0 obj");
    ASSERT_NE(p, std::string::npos);
    std::fill(d.begin() + std::ptrdiff_t(p), d.begin() + std::ptrdiff_t(p + 7), uint8_t(0)); // overwritten
    Validation v = check(FileType::PDF, d);
    EXPECT_EQ(v.verdict, Verification::Corrupted) << v.note;
    EXPECT_NE(v.note.find("object 3"), std::string::npos) << v.note;
}

// ------------------------------------------------------------ availability / status

TEST(Availability, IntactFileIsVerifiedWithFullConfidence) {
    Vol v(read_file(fixture_path("sample.pdf")), "a.pdf");
    VerifyResult r = verify_entry(*v.dev, v.e, true);
    EXPECT_EQ(r.status, RecoveryStatus::Verified) << r.basis;
    EXPECT_EQ(r.confidence, 100);
    EXPECT_EQ(r.avail.zero_bytes + r.avail.readable_nonzero, v.e.size);
    EXPECT_EQ(r.avail.unreadable, 0u);
    EXPECT_EQ(r.avail.missing, 0u);
}

TEST(Availability, AllZeroDataIsZeroFilled) {
    Vol v(std::vector<uint8_t>(20000, 0), "trimmed.docx");
    VerifyResult r = verify_entry(*v.dev, v.e, true);
    EXPECT_EQ(r.status, RecoveryStatus::ZeroFilled);
    EXPECT_EQ(r.confidence, 0);
    EXPECT_EQ(r.avail.readable_nonzero, 0u);
    EXPECT_EQ(r.avail.zero_bytes, 20000u);
    EXPECT_EQ(r.avail.first_zero, 0u);
    EXPECT_EQ(r.avail.zero_regions, 1u);
}

TEST(Availability, PartlyZeroedTextIsPartialWithMeasuredPercentages) {
    std::vector<uint8_t> t(8192, 'x');
    std::fill(t.begin() + 4096, t.begin() + 6144, uint8_t(0)); // 4 trimmed sectors
    Vol v(t, "notes.txt");
    VerifyResult r = verify_entry(*v.dev, v.e, true);
    EXPECT_EQ(r.status, RecoveryStatus::PartiallyRecoverable) << r.basis;
    EXPECT_EQ(r.avail.zero_bytes, 2048u);
    EXPECT_EQ(r.avail.readable_nonzero, 6144u);
    EXPECT_EQ(r.avail.first_zero, 4096u);
    EXPECT_NE(r.basis.find("75% of the data present"), std::string::npos) << r.basis;
    EXPECT_NE(r.basis.find("25% zero-filled"), std::string::npos) << r.basis;
    EXPECT_GT(r.confidence, 0);
    EXPECT_LT(r.confidence, 100);
}

TEST(Availability, PartlyZeroedArchiveIsCorrupted) {
    auto d = read_file(fixture_path("sample.docx"));
    size_t at = zip_entry_data(d, "word/document.xml");
    for (size_t i = 0; i < 24; ++i) d[at + i] = 0;
    Vol v(d, "report.docx");
    VerifyResult r = verify_entry(*v.dev, v.e, true);
    EXPECT_EQ(r.status, RecoveryStatus::Corrupted) << r.basis;
}

TEST(Availability, WrongContentIsCorrupted) {
    std::vector<uint8_t> other(9000, 'q'); // a .pdf whose clusters now hold other data
    Vol v(other, "invoice.pdf");
    VerifyResult r = verify_entry(*v.dev, v.e, true);
    EXPECT_EQ(r.verdict, Verification::Mismatch);
    EXPECT_EQ(r.status, RecoveryStatus::Corrupted);
}

TEST(Availability, NoDataLocationIsMetadataOnly) {
    Vol v(std::vector<uint8_t>(10, 'a'), "gone.jpg");
    v.e.size = 50000;
    v.e.extents.clear();
    VerifyResult r = verify_entry(*v.dev, v.e, true);
    EXPECT_EQ(r.status, RecoveryStatus::MetadataOnly);
}

TEST(Availability, UnreadableSectorsAreMeasuredNotHidden) {
    std::vector<uint8_t> t(8192, 'y');
    Vol v(t, "data.txt");
    auto f = std::make_shared<FaultDevice>(v.dev);
    f->bad_sectors = {4096 / 512 + 2};
    VerifyResult r = verify_entry(*f, v.e, true);
    EXPECT_EQ(r.status, RecoveryStatus::PartiallyRecoverable) << r.basis;
    EXPECT_EQ(r.avail.unreadable, 512u);
    EXPECT_NE(r.basis.find("512 bytes unreadable"), std::string::npos) << r.basis;
}

TEST(Availability, EveryUnreadableSectorIsUnrecoverable) {
    Vol v(std::vector<uint8_t>(1024, 'z'), "x.txt");
    auto f = std::make_shared<FaultDevice>(v.dev);
    f->bad_sectors = {8, 9};
    VerifyResult r = verify_entry(*f, v.e, true);
    EXPECT_EQ(r.status, RecoveryStatus::Unrecoverable) << r.basis;
}

TEST(Availability, EncryptedIsUnrecoverable) {
    Vol v(std::vector<uint8_t>(1024, 'z'), "x.txt");
    v.e.encrypted = true;
    EXPECT_EQ(verify_entry(*v.dev, v.e, true).status, RecoveryStatus::Unrecoverable);
}

TEST(Availability, BytesPastValidLengthAreNotCountedAsLoss) {
    std::vector<uint8_t> t(8192, 'k');
    std::fill(t.begin() + 4096, t.end(), uint8_t(0));
    Vol v(t, "log.txt");
    v.e.valid_size = 4096; // filesystem says the tail was never written
    VerifyResult r = verify_entry(*v.dev, v.e, true);
    EXPECT_EQ(r.avail.sparse, 4096u);
    EXPECT_EQ(r.avail.zero_bytes, 0u);
    EXPECT_EQ(r.status, RecoveryStatus::Verified) << r.basis;
}

TEST(Availability, QuickCheckOfLargeFileIsProvisional) {
    std::vector<uint8_t> t(200 * 1024, 'm');
    Vol v(t, "big.txt");
    VerifyResult r = verify_entry(*v.dev, v.e, false);
    EXPECT_EQ(r.status, RecoveryStatus::NotAnalyzed);
    EXPECT_FALSE(r.avail.complete);
    VerifyResult deep = verify_entry(*v.dev, v.e, true);
    EXPECT_TRUE(deep.avail.complete);
    EXPECT_EQ(deep.status, RecoveryStatus::Verified);
}

TEST(Availability, CarvedStatusMapping) {
    int c = 0;
    EXPECT_EQ(classify_carved(Verification::StructureValid, false, false, FileType::JPG, &c, nullptr), RecoveryStatus::Verified);
    EXPECT_EQ(c, 100);
    EXPECT_EQ(classify_carved(Verification::StructureValid, true, false, FileType::JPG, &c, nullptr), RecoveryStatus::PartiallyRecoverable);
    EXPECT_EQ(classify_carved(Verification::Corrupted, true, false, FileType::DOCX, &c, nullptr), RecoveryStatus::Corrupted);
    EXPECT_EQ(classify_carved(Verification::Truncated, false, true, FileType::PNG, &c, nullptr), RecoveryStatus::PartiallyRecoverable);
    EXPECT_LT(c, 100);
}

// ------------------------------------------------------------ recovery output

TEST(RecoveryOutput, AllZeroFileIsNotWrittenAndReportedZeroFilled) {
    Vol v(std::vector<uint8_t>(12000, 0), "erased.docx");
    TempDir out;
    RecoverResult rr = recover_entry(*v.dev, v.e, out.str(), v.e.name, nullptr);
    EXPECT_FALSE(rr.ok);
    EXPECT_EQ(rr.status, RecoveryStatus::ZeroFilled);
    EXPECT_NE(rr.error.find("zero"), std::string::npos);
    EXPECT_FALSE(file_exists(out.file("erased.docx")));
    EXPECT_FALSE(file_exists(out.file("erased.docx.arshpart")));
}

TEST(RecoveryOutput, IntactFileGetsVerifiedStatus) {
    Vol v(read_file(fixture_path("sample.xlsx")), "book.xlsx");
    TempDir out;
    RecoverResult rr = recover_entry(*v.dev, v.e, out.str(), v.e.name, nullptr);
    ASSERT_TRUE(rr.ok) << rr.error;
    EXPECT_EQ(rr.status, RecoveryStatus::Verified) << rr.note;
}

TEST(RecoveryOutput, PartlyZeroedFileIsWrittenButLabelledPartial) {
    std::vector<uint8_t> t(8192, 'p');
    std::fill(t.begin(), t.begin() + 1024, uint8_t(0));
    Vol v(t, "part.txt");
    TempDir out;
    RecoverResult rr = recover_entry(*v.dev, v.e, out.str(), v.e.name, nullptr);
    ASSERT_TRUE(rr.ok) << rr.error;
    EXPECT_EQ(rr.zero_bytes, 1024u);
    EXPECT_EQ(rr.status, RecoveryStatus::PartiallyRecoverable) << rr.note;
}

// ------------------------------------------------------------ robustness

TEST(AccuracyFuzz, MutatedArchivesAndPdfsNeverCrashOrPassAsIntact) {
    std::mt19937 rng(1234);
    for (const char* f : {"sample.docx", "sample.xlsx", "sample.pptx", "sample.zip", "sample.pdf"}) {
        const auto orig = read_file(fixture_path(f));
        FileType t = type_from_extension(f);
        int corrupted = 0;
        for (int i = 0; i < 1500; ++i) {
            auto d = orig;
            int flips = 1 + int(rng() % 8);
            for (int k = 0; k < flips; ++k) d[rng() % d.size()] ^= uint8_t(1 + rng() % 255);
            if (rng() % 4 == 0) d.resize(rng() % d.size() + 1);
            Validation v = check(t, d);
            EXPECT_LE(v.length, d.size());
            if (v.verdict == Verification::Corrupted) ++corrupted;
        }
        EXPECT_GT(corrupted, 0) << f;
    }
}
