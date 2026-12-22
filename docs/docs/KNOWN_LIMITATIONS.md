# Known limitations

## Physics of SSDs (not software limitations)
* **TRIM / garbage collection.** After deletion, most SSDs (and many USB/SD
  controllers) discard the blocks and return zeros. Such files are detected and
  reported as **ZERO_FILLED** and are never written as "recovered" files. No software can recover them.
* **Overwritten sectors** cannot be recovered.
* **Encryption.** BitLocker volumes are detected and must be unlocked in
  Windows first (then scan the unlocked volume). EFS-encrypted NTFS files cannot
  be recovered without the user's key.

## Recovery statuses (how to read them)
* **VERIFIED** – every byte readable and non-zero where the format requires it, and the format's structure
  (and for ZIP/Office/PDF, the content checksums/cross-references) validated.
* **PARTIALLY RECOVERABLE** – real data exists, but parts are zero-filled, unreadable, missing or reused.
  The percentage shown is measured, not estimated.
* **CORRUPTED** – data exists but fails content checks (CRC errors, broken objects, wrong content).
* **ZERO-FILLED**, **METADATA ONLY**, **UNRECOVERABLE** – nothing usable; cannot be selected for recovery.
* **Not analyzed** – large files (> 64 KB) only get a header check during Quick Scan; use *Verify (deep)*
  to read and measure every byte. Zero detection works per 512-byte sector: a sector containing even one
  non-zero byte counts as data.
* Formats without a content checksum (e.g. JPEG, MP4) can only be structure-checked: a file whose middle was
  overwritten by other non-zero data may still show as Verified. ZIP-based Office files and PDFs are checked
  much more strictly.
* Encrypted ZIP entries and compression methods other than stored/deflate cannot be content-checked;
  such archives stay at "header verified".

## Engine
* **NTFS-compressed** (LZNT1) streams are detected and marked *Unsupported*; decompression is not implemented.
* **NTFS** compressed files (LZNT1) are decompressed; compression units larger than 64 KiB
  (clusters over 4 KiB) are not supported. Alternate data streams are recovered.
  Records reused by new files are gone; deleted files whose MFT record was reused are only findable by Deep Scan.
* **FAT32 deleted files** have no cluster chain any more (the FAT entries are
  zeroed on deletion). Data is assumed to be contiguous from the start cluster;
  fragmented deleted files will be partly wrong. Their verification shows this.
  The first character of a deleted 8.3-only name is lost and shown as `_`.
  Some Windows versions also clear the high 16 bits of the start cluster on
  deletion; such files point to the wrong data, which verification reports as *Mismatch*.
* **exFAT** deleted files that used a FAT chain are recovered from the FAT if the
  chain is still intact; otherwise contiguous allocation is assumed (marked in the UI).
* Quick Scan filesystems: NTFS, FAT12/16/32, exFAT, ext2/3/4, HFS+/HFSX. **APFS and ReFS are
  identification only** (container/volume names, encryption, version): files cannot be listed
  or recovered by name from them; Deep Scan still recovers files by content. Extended MBR
  partitions are not enumerated.
* **ext4:** the Linux kernel clears a deleted file's size and block list and (since Linux 5.13)
  wipes its directory entry. Deleted files are rebuilt from older copies of inode-table and
  directory blocks kept in the jbd2 journal; once the journal has wrapped over them, only
  what remains is shown (often nothing). Inline-data files larger than 60 bytes, fscrypt
  encrypted files and `meta_bg` layouts are not fully supported.
* **HFS+:** deleted files are found only where their catalog record survived in B-tree node free
  space; often only the name survives (*Metadata only*). The HFS+ journal is not analysed;
  HFS+ compressed files (decmpfs) and resource forks are not recovered. The HFS+ test volume
  was built by our tool and checked with Apple's fsck, because no HFS+ driver was available here.
* **Lost Partition Scan** finds NTFS, FAT and exFAT volumes (including through backup boot
  sectors). Lost ext4/HFS+/APFS partitions are not searched for; disk images stored inside a
  volume can also be reported (marked "overlaps a current partition").
* **Image decoding:** baseline JPEG, PNG and GIF image data are fully decoded; progressive
  JPEG, TIFF and BMP are checked by structure only. Video files are checked by container
  structure; individual video/audio frames are not decoded.
* **Deep Scan** recovers contiguous data. Fragmented files are *detected* (CRC
  failures, broken structure, foreign headers inside the range) and marked with
  low confidence, but are not reassembled. Original names and folders are not
  available for carved files.
* **TXT carving** is heuristic and off by default (high false-positive rate).
  MP3 files without an ID3 tag need ≥16 consecutive valid frames.
* MP4/MOV files whose `moov` atom is missing are flagged as not playable.
* Maximum carve sizes per type are capped (e.g. JPEG 64 MiB, video 16 GiB) to bound the work on corrupt data.
* NTFS Quick Scan keeps the entry table in memory (roughly 200–500 bytes per MFT
  record), which is fine for typical volumes but large for MFTs with tens of millions of records.

## Application
* **Not yet built or run on Windows.** The WPF views, Windows dialogs, elevation,
  `WM_DEVICECHANGE` handling, raw `\\.\PhysicalDriveN` access, the destination
  physical-disk check (`IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS`) and the WiX MSI
  were written for Windows but could not be compiled or executed in the
  development environment. See TEST_RESULTS.md.
* For physical-disk sources, if the engine cannot *prove* that the destination is on another
  disk (e.g. network share, Storage Spaces), the destination is rejected (fail-safe).
* The preview decodes images up to the configured size limit (default 4 MiB); larger images are shown as hex.
  Documents, archives and videos are previewed up to 32 MiB. PDF text extraction does not
  handle fonts with custom encodings (shown as missing text, never as invented text).
* Saved filters persist between sessions; ticked files do not (they belong to a scan's results).
* Only one source is open at a time.
* No code signing is configured; SmartScreen will warn on unsigned installers.
