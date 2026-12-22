// Phase 2: NTFS compression (LZNT1), alternate data streams, FAT12/FAT16
// and the lost partition search. Fixtures come from tools/make_fixtures_phase2.py
// (real ntfs-3g / mkfs.vfat / mtools / sfdisk output).
#include "common/lznt1.hpp"
#include "fs/fat32.hpp"
#include "fs/lostpart.hpp"
#include "fs/ntfs.hpp"
#include "fs/partition.hpp"
#include "fs_common.hpp"
#include "platform/fileio.hpp"

using namespace arsh;
using namespace th;

namespace {

const FsEntry* find_any(const FsScanResult& r, const std::string& path) {
    for (auto& e : r.entries) if (!e.is_dir && e.path == path) return &e;
    return nullptr;
}

} // namespace

// ------------------------------------------------------------ LZNT1

TEST(Lznt1, UncompressedChunk) {
    std::vector<uint8_t> in = {0xFF, 0x3F}; // signature 3, uncompressed, 4096 bytes
    std::vector<uint8_t> data(4096);
    for (size_t i = 0; i < data.size(); ++i) data[i] = uint8_t(i * 7);
    in.insert(in.end(), data.begin(), data.end());
    std::vector<uint8_t> out(65536);
    size_t got = 0;
    ASSERT_EQ(lznt1_decompress(in.data(), in.size(), out.data(), out.size(), &got), Lznt1Status::Ok);
    ASSERT_EQ(got, 4096u);
    EXPECT_TRUE(std::equal(data.begin(), data.end(), out.begin()));
}

TEST(Lznt1, CompressedChunkWithBackReference) {
    // "abc" literals, then a back reference (offset 3, length 6) -> "abcabcabc".
    // At position 3 the split gives 12 length bits: token = (3-1) << 12 | (6-3).
    std::vector<uint8_t> chunk = {0x08, 'a', 'b', 'c', 0x03, 0x20};
    uint16_t h = uint16_t(0x8000 | 0x3000 | (chunk.size() - 1));
    std::vector<uint8_t> in = {uint8_t(h), uint8_t(h >> 8)};
    in.insert(in.end(), chunk.begin(), chunk.end());
    std::vector<uint8_t> out(4096);
    size_t got = 0;
    ASSERT_EQ(lznt1_decompress(in.data(), in.size(), out.data(), out.size(), &got), Lznt1Status::Ok);
    EXPECT_EQ(std::string(out.begin(), out.begin() + std::ptrdiff_t(got)), "abcabcabc");
}

TEST(Lznt1, RejectsCorruptInput) {
    std::vector<uint8_t> out(65536);
    size_t got = 0;
    const uint8_t bad_sig[] = {0x05, 0x00, 'a', 'b'};                    // signature bits != 3
    EXPECT_EQ(lznt1_decompress(bad_sig, sizeof bad_sig, out.data(), out.size(), &got), Lznt1Status::BadData);
    const uint8_t ref_first[] = {0x02, 0xB0, 0x01, 0x00, 0x10};         // back reference before any literal
    EXPECT_EQ(lznt1_decompress(ref_first, sizeof ref_first, out.data(), out.size(), &got), Lznt1Status::BadData);
    const uint8_t overrun[] = {0xFF, 0xBF, 0x00};                        // chunk claims 4096 bytes, has 1
    EXPECT_EQ(lznt1_decompress(overrun, sizeof overrun, out.data(), out.size(), &got), Lznt1Status::BadData);
    // Fuzz: never crashes, never writes past the unit.
    std::mt19937 rng(7);
    for (int i = 0; i < 20000; ++i) {
        std::vector<uint8_t> in(2 + rng() % 600);
        for (auto& b : in) b = uint8_t(rng());
        if (rng() % 2) { in[0] = uint8_t(rng()); in[1] = uint8_t(0xB0 | (rng() & 0x0F)); }
        lznt1_decompress(in.data(), in.size(), out.data(), 4096 * (1 + rng() % 16), &got);
        EXPECT_LE(got, 65536u);
    }
}

// ------------------------------------------------------------ NTFS compression + streams

TEST(NtfsCompression, DeletedAndLiveCompressedFilesRecoveredByteExact) {
    auto dev = mem(load_afx("ntfs_adv.afx"));
    FsScanResult r = scan_ntfs(*dev, nullptr);
    int compressed_seen = 0;
    for (auto& row : manifest("ntfs_adv.afx", "file")) {
        const FsEntry* e = find_entry(r, row.f[2], row.f[3] == "1");
        ASSERT_NE(e, nullptr) << row.f[2];
        EXPECT_EQ(e->deleted, row.f[3] == "1") << row.f[2];
        EXPECT_EQ(std::to_string(e->size), row.f[4]) << row.f[2];
        if (e->compressed) { ++compressed_seen; EXPECT_EQ(e->compression_unit, 65536u) << row.f[2]; }
        EXPECT_EQ(sha(read_entry(*dev, *e)), row.f[5]) << row.f[2];
    }
    // Budget.xlsx and tiny.txt are small enough to be resident (stored in the MFT record, never compressed).
    EXPECT_GE(compressed_seen, 2) << "the Comp folder's large files must be NTFS-compressed in the fixture";
}

TEST(NtfsCompression, CompressedFileHasRealCompressedSparseAndStoredUnits) {
    auto dev = mem(load_afx("ntfs_adv.afx"));
    FsScanResult r = scan_ntfs(*dev, nullptr);
    const FsEntry* e = find_entry(r, "\\Comp\\mixed.bin", true);
    ASSERT_NE(e, nullptr);
    ASSERT_TRUE(e->compressed);
    ExtentSource src(*dev, *e);
    int sparse = 0, stored = 0, packed = 0;
    for (uint64_t k = 0; k < src.unit_count(); ++k) {
        uint64_t a = src.unit_allocated(k);
        if (a == 0) ++sparse; else if (a >= e->compression_unit) ++stored; else ++packed;
    }
    EXPECT_GT(sparse, 0);
    EXPECT_GT(stored, 0);
    EXPECT_GT(packed, 0);
}

TEST(NtfsCompression, VerifyAndRecoverDecompress) {
    auto dev = mem(load_afx("ntfs_adv.afx"));
    FsScanResult r = scan_ntfs(*dev, nullptr);
    const FsEntry* e = find_entry(r, "\\Comp\\report.txt", true);
    ASSERT_NE(e, nullptr);
    VerifyResult v = verify_entry(*dev, *e, true);
    EXPECT_EQ(v.status, RecoveryStatus::Verified) << v.basis;
    EXPECT_EQ(v.avail.readable_nonzero, e->size);
    TempDir out;
    RecoverResult rr = recover_entry(*dev, *e, out.str(), e->name, nullptr);
    ASSERT_TRUE(rr.ok) << rr.error;
    std::string expect;
    for (auto& m : manifest("ntfs_adv.afx", "file")) if (m.f[2] == "\\Comp\\report.txt") expect = m.f[5];
    EXPECT_EQ(rr.sha256, expect);
    EXPECT_EQ(rr.status, RecoveryStatus::Verified);
}

TEST(NtfsCompression, CorruptCompressedUnitIsDetectedNotInvented) {
    auto img = load_afx("ntfs_adv.afx");
    auto dev0 = mem(img);
    FsScanResult r0 = scan_ntfs(*dev0, nullptr);
    const FsEntry* e0 = find_entry(r0, "\\Comp\\report.txt", true);
    ASSERT_NE(e0, nullptr);
    // Find the first real extent and zero its first cluster (simulated TRIM of compressed data).
    uint64_t off = 0;
    for (auto& x : e0->extents) if (!x.sparse) { off = x.offset; break; }
    ASSERT_GT(off, 0u);
    std::fill(img.begin() + std::ptrdiff_t(off), img.begin() + std::ptrdiff_t(off + 4096), uint8_t(0));
    auto dev = mem(img);
    FsScanResult r = scan_ntfs(*dev, nullptr);
    const FsEntry* e = find_entry(r, "\\Comp\\report.txt", true);
    ASSERT_NE(e, nullptr);
    VerifyResult v = verify_entry(*dev, *e, true);
    EXPECT_NE(v.status, RecoveryStatus::Verified) << v.basis;
    EXPECT_GT(v.avail.unreadable, 0u);
    EXPECT_GT(v.avail.readable_nonzero, 0u) << "other units must still decode";
}

TEST(NtfsStreams, AlternateDataStreamsFoundAndRecoveredByteExact) {
    auto dev = mem(load_afx("ntfs_adv.afx"));
    FsScanResult r = scan_ntfs(*dev, nullptr);
    auto rows = manifest("ntfs_adv.afx", "stream");
    ASSERT_EQ(rows.size(), 3u);
    for (auto& row : rows) {
        const FsEntry* e = find_entry(r, row.f[2], row.f[3] == "1");
        ASSERT_NE(e, nullptr) << row.f[2];
        EXPECT_TRUE(e->is_stream);
        EXPECT_EQ(e->deleted, row.f[3] == "1") << row.f[2];
        EXPECT_EQ(std::to_string(e->size), row.f[4]);
        EXPECT_EQ(sha(read_entry(*dev, *e)), row.f[5]) << row.f[2];
    }
    // The main stream is still its own entry.
    const FsEntry* main = find_entry(r, "\\plain.txt", true);
    ASSERT_NE(main, nullptr);
    EXPECT_FALSE(main->is_stream);
}

TEST(NtfsStreams, StreamRecoveryUsesSafeFileName) {
    auto dev = mem(load_afx("ntfs_adv.afx"));
    FsScanResult r = scan_ntfs(*dev, nullptr);
    const FsEntry* e = find_entry(r, "\\plain.txt:payload.bin", true);
    ASSERT_NE(e, nullptr);
    TempDir out;
    RecoverResult rr = recover_entry(*dev, *e, out.str(), e->name, nullptr);
    ASSERT_TRUE(rr.ok) << rr.error;
    // ':' is not allowed in Windows file names: the output name must not contain it.
    std::string fname = rr.output_path.substr(out.str().size());
    EXPECT_EQ(fname.find(':'), std::string::npos) << fname;
}

// ------------------------------------------------------------ FAT16 / FAT12

TEST(Fat16, BootSectorAndKind) {
    auto img = load_afx("fat16.afx");
    Fat32Boot b = parse_fat_boot(img.data(), 512);
    EXPECT_EQ(b.fat_bits, 16);
    EXPECT_EQ(b.label, "ARSHFAT16");
    EXPECT_GT(b.root_dir_bytes, 0u);
    auto dev = mem(img);
    EXPECT_EQ(detect_filesystem(*dev, 0), FsKind::FAT16);
    EXPECT_THROW(parse_fat32_boot(img.data(), 512), ParseError);
}

TEST(Fat16, LiveAndDeletedFilesRecoveredByteExact) {
    auto dev = mem(load_afx("fat16.afx"));
    FsScanResult r = scan_fat(*dev, nullptr);
    EXPECT_EQ(r.kind, FsKind::FAT16);
    check_fs_fixture("fat16.afx", *dev, r, 4);
}

TEST(Fat12, LiveAndDeletedFilesRecoveredByteExact) {
    auto dev = mem(load_afx("fat12.afx"));
    EXPECT_EQ(detect_filesystem(*dev, 0), FsKind::FAT12);
    FsScanResult r = scan_fat(*dev, nullptr);
    EXPECT_EQ(r.kind, FsKind::FAT12);
    check_fs_fixture("fat12.afx", *dev, r, 4);
}

// ------------------------------------------------------------ lost partitions

TEST(LostPartitions, FindsListedLostAndBackupOnlyVolumes) {
    auto dev = mem(load_afx("lost_disk.afx"));
    auto table = read_partitions(*dev);
    ASSERT_EQ(table.size(), 1u) << "only the FAT16 partition is in the table";
    auto found = find_lost_partitions(*dev, 0, dev->size(), nullptr);
    auto rows = manifest("lost_disk.afx", "lostpart");
    ASSERT_EQ(rows.size(), 3u);
    EXPECT_EQ(found.size(), 3u) << "backup boot regions must not be reported as extra volumes";
    for (auto& row : rows) {
        uint64_t off = std::stoull(row.f[2]);
        auto it = std::find_if(found.begin(), found.end(), [&](const LostPartition& p) { return p.offset == off; });
        ASSERT_NE(it, found.end()) << "missing partition at " << off;
        EXPECT_EQ(fs_name(it->fs), row.f[4]);
        EXPECT_EQ(it->found_by, row.f[5]);
        EXPECT_EQ(it->in_table, row.f[6] == "1");
        EXPECT_FALSE(it->evidence.empty());
    }
}

TEST(LostPartitions, Fat32VolumeWithBackupBootFoundOnce) {
    auto dev = mem(load_afx("gpt_disk.afx"));
    auto found = find_lost_partitions(*dev, 0, dev->size(), nullptr);
    ASSERT_EQ(found.size(), 2u);
    for (auto& p : found) { EXPECT_TRUE(p.in_table); EXPECT_EQ(p.found_by, "boot sector"); }
}

TEST(LostPartitions, VolumesWithDestroyedPrimaryBootFoundThroughBackup) {
    auto img = load_afx("gpt_disk.afx");
    auto parts0 = read_partitions(*mem(img));
    ASSERT_EQ(parts0.size(), 2u);
    for (auto& p : parts0) std::fill(img.begin() + std::ptrdiff_t(p.offset), img.begin() + std::ptrdiff_t(p.offset + 512), uint8_t(0));
    auto dev = mem(img);
    auto found = find_lost_partitions(*dev, 0, dev->size(), nullptr);
    ASSERT_EQ(found.size(), 2u);
    for (size_t i = 0; i < 2; ++i) {
        EXPECT_EQ(found[i].offset, parts0[i].offset);
        EXPECT_EQ(found[i].found_by, "backup boot sector");
    }
}

TEST(LostPartitions, LostVolumesCanBeScannedAndRecovered) {
    auto dev = mem(load_afx("lost_disk.afx"));
    auto found = find_lost_partitions(*dev, 0, dev->size(), nullptr);
    // NTFS whose primary boot sector was destroyed: Quick Scan through the backup.
    auto nt = std::find_if(found.begin(), found.end(), [](const LostPartition& p) { return p.fs == FsKind::NTFS; });
    ASSERT_NE(nt, found.end());
    auto vol = std::make_shared<SubDevice>(dev, nt->offset, nt->length);
    FsScanResult r = scan_ntfs(*vol, nullptr);
    check_fs_fixture("ntfs.afx", *vol, r);
    EXPECT_FALSE(r.warnings.empty()); // "using backup boot sector"
}

TEST(LostPartitions, NothingFoundOnBlankDiskAndCancellationWorks) {
    auto dev = mem(std::vector<uint8_t>(8 << 20, 0));
    EXPECT_TRUE(find_lost_partitions(*dev, 0, dev->size(), nullptr).empty());
    auto big = mem(load_afx("lost_disk.afx"));
    bool cancelled = false;
    int calls = 0;
    find_lost_partitions(*big, 0, big->size(), [&](uint64_t, uint64_t) { return ++calls < 3; }, &cancelled);
    EXPECT_TRUE(cancelled);
}

TEST(LostPartitions, RandomDataDoesNotProduceFalsePartitions) {
    std::mt19937 rng(99);
    std::vector<uint8_t> d(16 << 20);
    for (auto& b : d) b = uint8_t(rng());
    // Plant boot signatures with junk BPBs: they must be rejected by the metadata checks.
    for (size_t o = 0; o < d.size(); o += 65536) { d[o + 510] = 0x55; d[o + 511] = 0xAA; d[o] = 0xEB; }
    auto dev = mem(d);
    EXPECT_TRUE(find_lost_partitions(*dev, 0, dev->size(), nullptr).empty());
}
