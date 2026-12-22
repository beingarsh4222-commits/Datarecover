# Test results

**Run date:** 2026-12-21 · **Environment:** Linux x86_64 (Ubuntu 24.04), GCC 13.3, .NET SDK 10.0.116,
MinGW-w64 GCC 13 (Windows cross-compile). Full logs are in [`test-logs/`](test-logs/).

## Summary

| Suite | Result | Notes |
|---|---|---|
| Native engine – GoogleTest, Release | **215 / 215 passed** (5.6 s) | `test-logs/native_release_gtest.txt`, `.xml` |
| Native engine – GoogleTest, Debug + AddressSanitizer + UBSan | **215 / 215 passed**, 0 sanitizer reports | `test-logs/native_asan_ubsan_gtest.txt` |
| Managed – xUnit tests (offline runner) against the real `ArshEngine` | **81 / 81 passed** | `test-logs/managed_tests.txt` |
| Native engine – Windows x64 cross-compile (MinGW-w64): `ArshEngine.dll` + `arsh_tests.exe` | **Builds with no warnings** | DLL imports only KERNEL32 and msvcrt; 19 `arsh_*` exports (new: `arsh_find_partitions`) |
| Native tests executed **on Windows** | **Not run** | Wine is broken in the build sandbox, so the cross-compiled `arsh_tests.exe` could not run |
| MSVC (`ArshEngine.vcxproj`) build | **Passed for 1.0 on GitHub Actions; 1.1 not yet run** | Every CMake source file is listed in the vcxproj (checked) |
| WPF application build (`ArshRecovery.App`) | **Not run** | The WPF targeting pack needs NuGet, which the sandbox blocks. Static checks only: all XAML is well-formed and every `{Binding}` path resolves to an existing property |
| MSI build (WiX v5) | **Not run** | Needs Windows |
| Real hardware (USB SSD, NVMe) | **Not run** | Only synthetic images were used, per "never perform destructive testing against a real user SSD"; the engine is read-only anyway |

**Conclusion:** every feature that could be executed here passes its tests. Per
the project rule *"Do not declare the project complete until all implemented
features have passed their tests"*, the project is **not declared complete**:
the Windows-only parts (WPF views, raw `\\.\PhysicalDriveN` access, Windows
destination-disk check, device-change notifications, elevation, the MSI) still
need a passing run of `tools\build_release.ps1` and a manual smoke test on Windows 11.

## Phases 2–5 (added 2026-12-21)

| Area | Tests | Fixture / evidence |
|---|---|---|
| NTFS LZNT1 compression | `Lznt1.*`, `NtfsCompression.*` (incl. 20,000 fuzzed inputs) | `ntfs_adv.afx`: files compressed by **ntfs-3g**, deleted and recovered byte-exact; compressed, stored and sparse units all present; a zeroed compressed unit is detected, never invented |
| NTFS alternate data streams | `NtfsStreams.*` | resident and non-resident streams recovered byte-exact; ':' never reaches a Windows file name |
| FAT12 / FAT16 | `Fat16.*`, `Fat12.*` | `mkfs.vfat` + mtools, live and deleted files byte-exact |
| Lost Partition Scan | `LostPartitions.*` | `lost_disk.afx`: table lists only FAT16; exFAT and an NTFS whose primary boot sector was destroyed are found (via backup); backup boot regions are not double-counted; random data gives no false partitions |
| Reports | `Phase3Tests` | PDF reports pass the engine's own PDF cross-reference validator; CSV is UTF-8 with BOM, quoted, formula-injection safe |
| Diagnostics | `Phase3Tests` | log, crash report, troubleshooting zip (no file data, no database) |
| Filters | `Phase3Tests` | size/date/extension filters; filters restored after an app restart |
| Previews | `Phase4Tests` | Word/Excel/PowerPoint/PDF text, ZIP listing, MP4/MOV/AVI stream info, legacy Office text; DTDs refused (XXE), zip bombs capped, damaged/zero-filled files explained, random input never throws |
| Image decoding | `ImageDecode.*` | JPEG baseline entropy data, PNG IDAT (inflate + filters), GIF LZW are fully decoded; zeroed JPEG scan data, PNG damage with *recomputed valid CRCs*, broken GIF LZW all become **Corrupted** |
| Recovery pause | `Phase4Tests` | a paused queue does not progress; resume finishes; cancel while paused ends promptly |
| ext4 / ext2 | `Ext4.*` | `ext4.afx`, `ext2.afx`: written and deleted by the **Linux kernel driver** (loop mount). All 5 deleted ext4 files (incl. a deleted folder tree) recovered byte-exact with original names from the jbd2 journal; with the journal wiped, nothing is invented; reused blocks flagged; 60 fuzzed images ASan-clean |
| HFS+ | `HfsPlus.*` | `hfsplus.afx`: created by Apple's `mkfs.hfsplus`, files added by `tools/hfsplus_build.py`, accepted by Apple's `fsck.hfsplus`. Live files incl. a 10-extent file (extents overflow) byte-exact; deleted records found in node slack: 2 recovered byte-exact, 1 name-only (Metadata only), 1 fully overwritten (not reported) |
| APFS / ReFS | `Apfs.*`, `Refs.*`, `Phase5Tests` | identification only; container/volume headers built to Apple's published layout with real Fletcher-64 checksums (no APFS creation tool could run here); bad checksums rejected; Quick Scan explains and points to Deep Scan |

**Bug found and fixed by these tests:** a deleted file known only by its name had size 0 and was reported as a "verified empty file". Unknown size is now tracked explicitly; such files are always *Metadata only* and are never written as recovered files.

## Phase 1 – recovery accuracy (added 2026-12-21)

| Area | Tests | What is proven |
|---|---|---|
| DEFLATE decoder | `Inflate.*` + 300 zlib round-trips + 20,000 fuzzed inputs (ASan/UBSan clean) | Byte-exact against zlib; bad/truncated data and output limits are rejected |
| ZIP / DOCX / XLSX / PPTX | `ZipContent.*`, `XmlCheck.*` | Every entry is decompressed and CRC-32 checked; damaged or zeroed entry data and missing required OOXML parts give **Corrupted** |
| PDF | `PdfContent.*` | Every in-use cross-reference entry must point to `N G obj`; overwritten objects give **Corrupted** |
| Availability / status | `Availability.*` | Real vs zero-filled vs unreadable vs missing vs sparse bytes measured exactly; all six statuses produced from evidence |
| Recovery output | `RecoveryOutput.*` | All-zero files are **not written** (status ZERO_FILLED); partly-zeroed files are written and labelled PARTIALLY_RECOVERABLE |
| Robustness | `AccuracyFuzz.*` | 7,500 mutated archives/PDFs: no crash, no out-of-bounds, damage detected |
| App | `RecoveryStatusTests` (9) | Statuses flow from engine to UI; status filter; only Verified / Partial / Not-analyzed files can be ticked; old saved sessions still load |

## How the fixtures were made
`tools/make_fixtures.py` creates real filesystems with the real tools, then deletes files through the real drivers:

* **NTFS** (24 MiB, 4 KiB clusters): `mkntfs`, files written and deleted through `ntfs-3g`.
* **FAT32** (48 MiB, 4 KiB clusters): `mkfs.vfat -F 32`, `mcopy`, `mdel`, `mdeltree`.
* **exFAT** (16 MiB): `mkfs.exfat`, mounted through `exfat-fuse` on a loop device.
* **GPT disk** (FAT32 + exFAT partitions, `sgdisk`) and **MBR disk** (NTFS, `sfdisk`).
* **Carving image:** 23 real files (Pillow JPEG/PNG/GIF/BMP/TIFF, hand-built PDF and OLE `.doc`/`.xls`,
  `zipfile` DOCX/XLSX/PPTX/ZIP, `rar` RAR5, hand-built RAR4, `7z`, `ffmpeg` MP4/MOV/AVI/MKV/MP3/WAV, text)
  at sector-aligned offsets separated by zero and random gaps, plus a duplicate PNG, a CRC-corrupted PNG
  and a JPEG split in two around a GIF (fragmented).

Every file has its SHA-256 in `manifest.tsv`. Recovery tests compare recovered bytes against these hashes.

## Requirement trace

| Requirement | Implementation | Verified by | Status |
|---|---|---|---|
| Physical disk enumeration, USB/external, sizes, sector sizes | `platform/disks.cpp` (Windows IOCTLs; Linux sysfs) | `CApi.ListDisksReturnsJsonArray`, `ListDisksDoesNotThrow` (Linux path); Windows path cross-compiled only | Partly verified |
| Partition identification (MBR/GPT/none), FS detection | `fs/partition.cpp` | `Partition.*` (7 tests incl. corrupt GPT, out-of-range entries, 200 garbage images) | ✅ |
| Logical/physical alignment | `arsh_source_info` `aligned_4k`/`aligned_physical`; Disk Info warnings | `Partition.GptDiskEnumerated`, `SourceInfoReportsGptPartitions` | ✅ |
| Read-only source, safe handles | `BlockDevice` has no write API; `open_read_only`; SafeHandles in C# | By construction; all tests open sources read-only | ✅ (by design) |
| Disk removal detection | `IoStatus::DeviceGone` → `DeviceRemovedException`; `WM_DEVICECHANGE` | `Ntfs.DeviceRemovalAbortsScan`, `Carver.DeviceRemovalThrows`, `Recovery.SourceRemoval…`, `Imaging.DeviceRemovalIsResumable` | ✅ engine; WM_DEVICECHANGE not run |
| Explicit consent before raw access | Consent dialog + `ARSH_OPEN_CONSENT_GIVEN` | `CApi.RawDiskRequiresConsent`, `RawDiskWithoutConsentIsRefused`, `PhysicalDiskRequiresConsentAndElevation` | ✅ |
| Admin only when necessary | `asInvoker` manifest + on-demand `runas` restart | `PhysicalDiskRequiresConsentAndElevation` (view-model logic) | ✅ logic; UAC not run |
| Sector imaging, block size, bad-sector log, pause/resume, SHA-256, verify, recovery from image | `imaging/imager.cpp` | `Imaging.*` (8 tests: exact copy, bad sectors zero-filled and logged, pause/resume identical hash, removal then resume, refuse overwrite, tamper detection, wrong-source map), `ImagingFromViewModel…` | ✅ |
| NTFS: boot, MFT, attributes, deleted records, directories, runs, non-resident, clusters | `fs/ntfs.cpp` | `Ntfs.*` (14 tests: byte-exact recovery of 7 deleted and 4 live files, deleted directory tree, resident data, run decoding and malformed runs, backup boot, torn fixups, 60 fuzz rounds, cancellation, removal) | ✅ |
| FAT32: boot, FAT, deleted entries, chains | `fs/fat32.cpp` | `Fat32.*` (9 tests: byte-exact recovery, deleted LFN restore, backup boot, reused clusters flagged, circular chain, fuzzing) | ✅ |
| exFAT: boot region, bitmap, entry sets, mapping, deleted entries | `fs/exfat.cpp` | `Exfat.*` (6 tests: byte-exact recovery, checksums, backup boot region, both regions bad, fuzzing) | ✅ |
| Bounds checking and malformed metadata | `checked.hpp`, `ByteView`, `require()` | Fuzz tests on every parser and validator; ASan/UBSan run clean | ✅ |
| Carving: signatures, header/footer, size, duplicates, confidence, fragmentation, validators | `carve/formats.cpp`, `carve/carver.cpp` | `FormatSample.*` (66 = 22 formats × exact length, truncation, 150 mutations), `Carver.*` (9), `Formats.*` (5) | ✅ |
| 21 formats (JPG…7Z) | 22 validators (RAR4 and RAR5 separately) | `FormatSample.StructureValidAndExactLength/*` | ✅ |
| Never claim recoverable before verifying | `verify_entry`, carve validation, post-write validation; UI shows the verdict | `TrimmedDataDetectedAsZeroed`, `OverwrittenDataDetectedAsMismatch`, `VerificationDetectsTrimmedData`, `RecoveryQueueRunsVerifiesRecordsAndSkips` | ✅ |
| Mark uncertain / fragmented results | `fragmented`, `size_estimated`, confidence | `Carver.CorruptAndFragmentedFilesMarkedUncertain` | ✅ |
| Recovery: selection, queue, per-file progress, SHA-256 verify, error reports, duplicate names | `recovery/recovery.cpp`, `RecoveryQueue` | `Recovery.*` (9), `RecoveryQueueRunsVerifiesRecordsAndSkips`, `QuickScanResultsPreviewAndRecoverWorkflow` | ✅ |
| Reject destination on source disk | Engine physical-disk check + `DestinationValidator` | `DestinationValidatorTests` (4), `Recovery.DestinationValidation`; Windows IOCTL path not run | Partly verified |
| Never silently overwrite | `CREATE_NEW`/`O_EXCL`, no-replace rename, `(n)` names | `Recovery.NeverOverwritesExistingFiles`, `Imaging.RefusesToOverwriteExistingImage` | ✅ |
| Interrupted scans and resume | SQLite sessions + engine `next_offset` | `Carver.InterruptedScanResumesWithoutLosingFiles`, `DeepScanSessionsCheckpointAndResume`, `DeepScanPausesPersistsAndResumes` | ✅ |
| 12 screens, navigation, progress, cancellation, errors, state persistence | Presentation view models + WPF views | `HasAllTwelveScreensAndNavigates`, `SettingsSaveAndStatePersist`, workflow tests | ✅ logic; views not rendered |
| Treat recovered files as untrusted; never execute | In-memory previews; shell only reveals folders | `PreviewTests` (truncated images never decoded) | ✅ |
| SQLite | `Data/Sqlite.cs` (OS SQLite), repositories | `StorageTests` (3) | ✅ |
| SSD TRIM / GC / encryption / overwrite explanation | Dashboard, Disk Info, About, licence, reports | `FormattingTests.OnlyMeaningfulVerdictsAreRecoverable`, `AboutListsSsdLimitations` | ✅ |
| Installer, bundled runtimes | WiX v5 `Package.wxs`, self-contained publish, static CRT | Not built | ❌ not verified |

## Defects found by the tests and fixed during development
* Out-of-bounds read in signature matching (BMP/MOV checks read past a 16-byte header), caught by AddressSanitizer.
* FAT32 ignored the Windows NT lowercase-name flags (8.3 names such as `portrait.png` came back upper-case).
* The PDF validator rejected small PDFs whose `startxref` sat near the end of the data.
* The MP3 validator accepted a stream cut mid-frame and could report a length past the data end.
* Skipped recovery jobs (e.g. TRIM-zeroed files) were not written to Recovery History.
