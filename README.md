# ARSH SSD RECOVERY PRO

Independent Windows 11 data-recovery application: a native C++20 recovery engine
(own NTFS / FAT12/16/32 / exFAT / ext2/3/4 / HFS+ parsers, APFS and ReFS identification,
lost partition search, file carving, disk imaging, verified recovery)
behind a C ABI, and a WPF (.NET 10, MVVM) desktop application.

No third-party or commercial recovery engines are used, and the app does not
wrap Windows File Recovery. Windows APIs are used only to enumerate disks and
read sectors.

> **Status (1.1.0):** the native engine and all application logic pass their
> automated tests here (215 native + 81 managed tests, sanitizer-clean). The
> 1.0 build passed on Windows (GitHub Actions); the 1.1 WPF views and MSI must
> be built and checked on Windows again. See [docs/TEST_RESULTS.md](docs/TEST_RESULTS.md).
> Per the project rules, the release is **not declared complete** until it is
> built and tested on Windows 11 hardware.

---

## What it does

| Area | Implementation |
|---|---|
| Drive access | Physical disk enumeration (`IOCTL_STORAGE_QUERY_PROPERTY`, geometry, alignment, seek-penalty → SSD, TRIM), USB / external detection, volume ↔ disk mapping, logical / physical sector sizes. Sources are opened `GENERIC_READ` only; the engine's device interface has **no write method**. |
| Consent & privileges | Per-disk consent dialog. The engine refuses raw devices without `ARSH_OPEN_CONSENT_GIVEN`. The app runs `asInvoker` and restarts elevated only when a physical disk is opened. |
| Disk imaging | Sector-by-sector imaging, configurable block size, per-sector retry on errors, zero-filled bad-sector map and log, pause / resume (the SHA-256 state is checkpointed), image verification, recovery from images. |
| Recovery status | Every file gets a measured status: **Verified**, **Partially recoverable**, **Corrupted**, **Zero-filled** (SSD TRIM), **Metadata only** or **Unrecoverable**, with the exact real / zero-filled / unreadable / missing byte counts and an evidence-based confidence. Office files (every ZIP entry CRC-checked), PDFs (every cross-reference object checked), JPEG/PNG/GIF (image data fully decoded) get content-level checks. |
| More filesystems | NTFS LZNT1-compressed files (decompressed unit by unit) and alternate data streams; FAT12/FAT16; ext2/3/4 (extents and block maps; deleted files rebuilt from the ext4 journal); HFS+/HFSX (catalog and extents overflow B-trees, deleted records from node free space); APFS and ReFS identified with volume names and encryption state. |
| Lost Partition Scan | Finds NTFS, FAT and exFAT volumes missing from the partition table, including ones whose primary boot sector is destroyed (via backup boot sectors), verified by their metadata. |
| Reports & diagnostics | PDF and CSV reports for scans, recoveries and history; size/date/extension/status filters saved between sessions; daily diagnostic log, crash reports, a troubleshooting .zip export. |
| Quick Scan | NTFS: boot sector + backup, MFT via `$MFT` data runs, fixups, attributes, `$ATTRIBUTE_LIST`, resident and non-resident data, `$Bitmap` reuse detection, deleted records, directory reconstruction with sequence checks and `$Orphans`. FAT32: BPB + backup, FAT, chains with loop detection, deleted entries, deleted LFN recovery via checksum. exFAT: boot-region checksum + backup, allocation bitmap, FAT, entry sets (live and deleted), `NoFatChain`, `ValidDataLength`. |
| Deep Scan | Sector-aligned signature scan with structural validators for JPG, PNG, GIF, BMP, TIFF, PDF, DOC/XLS/PPT, DOCX/XLSX/PPTX, ZIP, RAR4/RAR5, 7Z, MP4, MOV, AVI, MKV, MP3, WAV and TXT. Validators find the real end of each file, verify CRCs, and flag fragmentation, duplicates (SHA-256) and confidence. Unreadable sectors are skipped and counted. Scans are resumable after pause, crash or disconnection. |
| Verification | Nothing is labelled recoverable before its contents are checked: TRIM-zeroed data, signature mismatches (overwritten), reused clusters and compressed or encrypted streams are detected and shown. |
| Recovery | Queue with per-file progress. Output is created with "create-new" semantics: no silent overwrite, ` (n)` names on collisions, temp file then rename. Each file is read back and SHA-256 compared, then format-validated. Partial failures produce an error report. Destinations on the source disk are rejected, using the engine's physical-disk check plus mount-point checks. |
| UI | Premium dark WPF UI (#0B0D12 / #111722 / #171D28 / orange #F97316 / green #22C55E) with 12 screens: Dashboard, Drive Selection, Disk Information, Disk Imaging, Quick Scan, Deep Scan, Scan Results, File Preview, Recovery Manager, Recovery History, Settings, About. Includes cancellation, error banners, SQLite history and resumable scans, settings, and window and last-page state persistence. |

## Repository layout

```
ArshSSDRecoveryPro.sln          Visual Studio solution (engine vcxproj + C# projects)
engine/                         Native C++20 engine
  include/arsh/arsh_engine.h    C ABI
  src/common|io|fs|carve|imaging|recovery|platform|capi
  tests/                        GoogleTest suite + synthetic fixtures (*.afx, manifest.tsv)
  msvc/ArshEngine.vcxproj       MSBuild project for ArshEngine.dll
  CMakeLists.txt, CMakePresets.json
app/
  src/ArshRecovery.Core         Interop (P/Invoke), SQLite, services (net10.0)
  src/ArshRecovery.Presentation ViewModels for all 12 screens (net10.0, UI-agnostic)
  src/ArshRecovery.App          WPF views, theme, Windows services (net10.0-windows)
  tests/ArshRecovery.Tests      xUnit tests (unit + engine interop + view-model workflows)
installer/                      WiX v5 MSI (Package.wxs, .wixproj)
tools/make_fixtures.py          Regenerates fixtures with real mkntfs/ntfs-3g, mtools, exfat-fuse
tools/make_fixtures_phase2.py   NTFS compression/streams (ntfs-3g), FAT12/16, lost-partition disk
tools/make_fixtures_phase5.py   ext4/ext2 written and deleted by the Linux kernel; HFS+ (see hfsplus_build.py)
tools/build_release.ps1         Build -> test -> publish -> MSI (stops on any failure)
docs/                           BUILD, TEST_RESULTS, KNOWN_LIMITATIONS
```

## Quick start (Windows 11)

```powershell
# Visual Studio 2022 17.12+ with "Desktop development with C++" and ".NET desktop development",
# .NET 10 SDK, CMake 3.20+
powershell -ExecutionPolicy Bypass -File tools\build_release.ps1
# -> artifacts\installer\ArshSSDRecoveryPro-1.1.0-x64.msi
```

Or open `ArshSSDRecoveryPro.sln`, select **Release | x64**, build, and run
`ArshRecovery.App`. Full details are in [docs/BUILD.md](docs/BUILD.md).

## Safety model

* Source devices and images go through `open_read_only()`, which uses `CreateFileW(GENERIC_READ)` / `open(O_RDONLY)`.
  The `BlockDevice` interface has no write operation, and the engine never formats, repairs, initialises or mounts anything.
* Raw disks need explicit consent (UI dialog plus an engine flag) and administrator rights, requested on demand.
* Every offset and length from disk metadata is bounds-checked, and arithmetic is overflow-checked (`checked.hpp`, `ByteView`).
  Parsers are fuzzed in the test suite and run under AddressSanitizer and UBSan.
* Recovered files are untrusted. They are never opened or executed; previews are decoded in memory with size limits.
* Existing files are never silently overwritten (`CREATE_NEW` / `O_EXCL`, no-replace rename).
* Destinations on the source's physical disk are rejected (`IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS`).

## SSD reality check

On SSDs, **TRIM and garbage collection often erase deleted data permanently**,
sometimes within seconds. **Encryption** (BitLocker / EFS) makes raw data
unusable without the key, and **overwritten sectors cannot be recovered by any
software**. The app explains this on the Dashboard, the Disk Information screen
(when the disk reports SSD or TRIM), the About screen, the installer licence and
every recovery report. It also reports TRIM-zeroed files as *not recoverable*
instead of producing empty files.
