#include "recovery.hpp"
#include "../carve/source.hpp"
#include "../common/bytes.hpp"
#include "../common/sha256.hpp"
#include "../platform/fileio.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace arsh {

namespace {

// Source wrapper that zero-fills unreadable ranges and counts them.
class TolerantDeviceSource : public Source {
public:
    TolerantDeviceSource(BlockDevice& d, uint64_t base, uint64_t len) : d_(d), base_(base), len_(len) {}
    uint64_t size() const override { return len_; }
    bool read(uint64_t off, void* buf, size_t len) override {
        if (!range_within(off, len, len_)) return false;
        uint8_t* out = static_cast<uint8_t*>(buf);
        IoResult r = d_.read_at(base_ + off, out, len);
        if (r.status == IoStatus::DeviceGone) { gone = true; return false; }
        if (r.status == IoStatus::Ok && r.bytes == len) return true;
        for (size_t s = 0; s < len; s += 512) {
            size_t k = std::min<size_t>(512, len - s);
            IoResult rr = d_.read_at(base_ + off + s, out + s, k);
            if (rr.status == IoStatus::DeviceGone) { gone = true; return false; }
            if (rr.status != IoStatus::Ok || rr.bytes != k) { std::memset(out + s, 0, k); unreadable += k; }
        }
        return true;
    }
    uint64_t unreadable = 0;
    bool gone = false;

private:
    BlockDevice& d_;
    uint64_t base_, len_;
};

bool all_zero(const uint8_t* p, size_t n) {
    for (size_t i = 0; i < n; ++i) if (p[i]) return false;
    return true;
}

} // namespace

const char* recovery_status_name(RecoveryStatus s) {
    switch (s) {
    case RecoveryStatus::NotAnalyzed: return "NOT_ANALYZED";
    case RecoveryStatus::Verified: return "VERIFIED";
    case RecoveryStatus::PartiallyRecoverable: return "PARTIALLY_RECOVERABLE";
    case RecoveryStatus::Corrupted: return "CORRUPTED";
    case RecoveryStatus::ZeroFilled: return "ZERO_FILLED";
    case RecoveryStatus::MetadataOnly: return "METADATA_ONLY";
    case RecoveryStatus::Unrecoverable: return "UNRECOVERABLE";
    }
    return "NOT_ANALYZED";
}

namespace {
std::string pct(uint64_t part, uint64_t whole) {
    if (whole == 0) return "0%";
    double p = 100.0 * double(part) / double(whole);
    char b[32];
    std::snprintf(b, sizeof b, p > 0 && p < 1 ? "%.1f%%" : "%.0f%%", p);
    return b;
}
} // namespace

Availability analyze_availability(BlockDevice& vol, const FsEntry& e, const ProgressFn& progress) {
    Availability a;
    a.size = e.size;
    if (e.size == 0) { a.complete = true; return a; }
    const uint64_t valid = e.valid_size == UINT64_MAX ? e.size : std::min(e.valid_size, e.size);
    bool prev_zero = false;
    auto account_zero = [&](uint64_t logical, uint64_t n, bool zero) {
        if (zero) {
            a.zero_bytes += n;
            if (!prev_zero) { ++a.zero_regions; if (a.first_zero == UINT64_MAX) a.first_zero = logical; }
        } else {
            a.readable_nonzero += n;
        }
        prev_zero = zero;
    };
    if (e.resident) {
        a.mapped = std::min<uint64_t>(e.size, e.resident_data.size());
        for (uint64_t o = 0; o < a.mapped; o += 512) {
            uint64_t n = std::min<uint64_t>(512, a.mapped - o);
            account_zero(o, n, all_zero(e.resident_data.data() + o, size_t(n)));
        }
        a.missing = e.size - a.mapped;
        a.complete = true;
        return a;
    }
    if (e.compressed && e.compression_unit) {
        // Measure the decompressed stream unit by unit.
        ExtentSource src(vol, e);
        src.set_tolerant(true);
        const uint64_t cu = e.compression_unit;
        std::vector<uint8_t> u(static_cast<size_t>(cu));
        for (uint64_t k = 0; k < src.unit_count(); ++k) {
            uint64_t pos = k * cu, n = std::min<uint64_t>(cu, e.size - pos);
            if (progress && !progress(pos, e.size)) return a;
            uint64_t alloc = src.unit_allocated(k);
            a.mapped += alloc ? n : 0;
            if (alloc == 0) {
                // A sparse unit inside the allocated range is genuinely empty data;
                // past the end of the runs it is missing.
                bool covered = false;
                uint64_t total = 0;
                for (const Extent& x : e.extents) total += x.length;
                covered = pos < total;
                if (covered) { a.sparse += n; a.mapped += n; } else a.missing += n;
                prev_zero = false;
                continue;
            }
            uint64_t before = src.unreadable_bytes();
            if (!src.read(pos, u.data(), size_t(n))) {
                if (src.device_gone()) { a.device_gone = true; return a; }
                a.unreadable += n; prev_zero = false; continue;
            }
            if (src.unreadable_bytes() != before) { a.unreadable += n; prev_zero = false; continue; }
            for (uint64_t o = 0; o < n; o += 512) {
                uint64_t m = std::min<uint64_t>(512, n - o);
                account_zero(pos + o, m, all_zero(u.data() + o, size_t(m)));
            }
        }
        a.complete = true;
        if (progress) progress(e.size, e.size);
        return a;
    }
    std::vector<uint8_t> buf(1u << 20);
    uint64_t logical = 0;
    for (const Extent& x : e.extents) {
        if (logical >= e.size) break;
        uint64_t len = std::min<uint64_t>(x.length, e.size - logical);
        a.mapped += len;
        for (uint64_t done = 0; done < len;) {
            uint64_t pos = logical + done;
            if (progress && !progress(pos, e.size)) return a;
            uint64_t n = std::min<uint64_t>(buf.size(), len - done);
            // Bytes past the valid data length or in sparse runs are defined as
            // zero by the filesystem: legitimately empty, not lost data.
            if (x.sparse || pos >= valid) {
                if (!x.sparse) n = std::min<uint64_t>(n, len - done);
                a.sparse += n; prev_zero = false; done += n; continue;
            }
            if (pos + n > valid) n = valid - pos;
            IoResult r = vol.read_at(x.offset + done, buf.data(), size_t(n));
            if (r.status == IoStatus::DeviceGone) { a.device_gone = true; return a; }
            bool ok = r.status == IoStatus::Ok && r.bytes == n;
            for (uint64_t o = 0; o < n; o += 512) {
                uint64_t k = std::min<uint64_t>(512, n - o);
                if (!ok) {
                    IoResult rr = vol.read_at(x.offset + done + o, buf.data() + o, size_t(k));
                    if (rr.status == IoStatus::DeviceGone) { a.device_gone = true; return a; }
                    if (rr.status != IoStatus::Ok || rr.bytes != k) { a.unreadable += k; prev_zero = false; continue; }
                }
                account_zero(pos + o, k, all_zero(buf.data() + o, size_t(k)));
            }
            done += n;
        }
        logical += len;
    }
    a.missing = e.size > a.mapped ? e.size - a.mapped : 0;
    a.complete = true;
    if (progress) progress(e.size, e.size);
    return a;
}

RecoveryStatus classify(Verification v, const Availability& a, const FsEntry* e, int* confidence, std::string* basis) {
    int conf = 0;
    std::string why;
    RecoveryStatus st;
    const bool conflict = e && e->alloc_conflict;
    const uint64_t present = a.readable_nonzero + a.sparse;
    if (e && e->size_unknown) { st = RecoveryStatus::MetadataOnly; why = "only the name survives: size and data location are unknown"; }
    else if (e && e->encrypted) { st = RecoveryStatus::Unrecoverable; why = "encrypted data cannot be decrypted"; }
    else if (e && e->compressed && !e->compression_unit && !e->resident) { st = RecoveryStatus::Unrecoverable; why = "NTFS-compressed with an unsupported compression unit size"; }
    else if (a.size == 0) { st = RecoveryStatus::Verified; conf = 100; why = "empty file"; }
    else if (a.mapped == 0) { st = RecoveryStatus::MetadataOnly; why = "only the name and size survive; no data location exists"; }
    else if (a.readable_nonzero == 0 && a.sparse == 0) {
        if (a.unreadable > 0 && a.zero_bytes == 0) { st = RecoveryStatus::Unrecoverable; why = "every data sector returned a read error"; }
        else { st = RecoveryStatus::ZeroFilled; why = "all " + std::to_string(a.zero_bytes) + " readable bytes are zeros (consistent with SSD TRIM; the data is gone)"; }
    }
    else if (v == Verification::Mismatch && (a.zero_bytes > 0 || a.unreadable > 0)) {
        // The type check failed, but erased/unreadable regions explain it: the
        // remaining bytes are genuine data, so this is partial, not corrupt.
        st = RecoveryStatus::PartiallyRecoverable;
        conf = std::max(1, std::min(30, int(30.0 * double(present) / double(a.size) + 0.5)));
        why = pct(present, a.size) + " of the data present; zero-filled or unreadable regions prevent confirming the file format";
    }
    else if (v == Verification::Mismatch) {
        st = RecoveryStatus::Corrupted; conf = 5;
        why = "data is present but does not match the file type (likely overwritten by other data)";
    }
    else if (v == Verification::Corrupted) {
        st = RecoveryStatus::Corrupted; conf = 10;
        why = "data is present but content checks failed";
    }
    else {
        const bool clean = a.unreadable == 0 && a.missing == 0 && !conflict;
        if (clean && v == Verification::StructureValid) {
            st = RecoveryStatus::Verified; conf = 100;
            why = "format structure fully validated; all " + std::to_string(a.size) + " bytes readable";
            if (a.zero_bytes) why += " (" + std::to_string(a.zero_bytes) + " zero bytes are part of the valid file)";
        } else if (clean && v == Verification::NoValidator && a.zero_bytes == 0) {
            st = RecoveryStatus::Verified; conf = 85;
            why = "all data readable and non-zero; this file type has no structural validator";
        } else {
            st = RecoveryStatus::PartiallyRecoverable;
            int base = v == Verification::StructureValid ? 90 : v == Verification::HeaderValid ? 70 :
                       v == Verification::NoValidator ? 60 : v == Verification::Truncated ? 45 : 40;
            double frac = double(present) / double(a.size);
            conf = std::max(1, std::min(95, int(base * frac + 0.5)));
            why = pct(present, a.size) + " of the data present";
            if (a.zero_bytes) why += "; " + pct(a.zero_bytes, a.size) + " zero-filled in " + std::to_string(a.zero_regions) + " region(s)";
            if (a.unreadable) why += "; " + std::to_string(a.unreadable) + " bytes unreadable";
            if (a.missing) why += "; " + std::to_string(a.missing) + " bytes have no data location";
            if (conflict) why += "; some clusters now belong to other files";
            if (v == Verification::Truncated) why += "; format structure incomplete";
            if (v == Verification::HeaderValid) why += "; header valid, full structure not confirmed";
        }
    }
    if (confidence) *confidence = conf;
    if (basis) *basis = why;
    return st;
}

RecoveryStatus classify_carved(Verification v, bool fragmented, bool size_estimated, FileType t, int* confidence, std::string* basis) {
    RecoveryStatus st;
    int conf = 0;
    std::string why;
    if (v == Verification::StructureValid && !fragmented && !size_estimated) {
        st = RecoveryStatus::Verified; conf = 100; why = "format structure fully validated (found by signature; original name unknown)";
    } else if (v == Verification::Corrupted || v == Verification::Mismatch) {
        st = RecoveryStatus::Corrupted; conf = 10; why = "content checks failed (fragmented or overwritten)";
    } else if (v == Verification::Unreadable || v == Verification::Zeroed) {
        st = RecoveryStatus::Unrecoverable; why = "no usable data";
    } else {
        st = RecoveryStatus::PartiallyRecoverable;
        conf = v == Verification::StructureValid ? 60 : v == Verification::HeaderValid ? 50 : t == FileType::TXT ? 30 : 25;
        why = fragmented ? "file appears fragmented: only the first contiguous part can be recovered"
            : size_estimated ? "end of file not found: size estimated" : "structure only partly confirmed";
    }
    if (confidence) *confidence = conf;
    if (basis) *basis = why;
    return st;
}

VerifyResult verify_entry(BlockDevice& vol, const FsEntry& e, bool deep) {
    VerifyResult r;
    auto finish = [&](Verification v) {
        r.verdict = v;
        if (r.avail.complete) r.status = classify(v, r.avail, &e, &r.confidence, &r.basis);
        return r;
    };
    if (e.is_dir) { r.verdict = Verification::NoValidator; r.note = "directory"; return r; }
    if (e.size_unknown) {
        r.avail.complete = true;
        r.note = e.note.empty() ? "only the name survives" : e.note;
        return finish(Verification::Unreadable);
    }
    if ((e.compressed && !e.compression_unit && !e.resident) || e.encrypted) {
        r.note = e.encrypted ? "EFS-encrypted data cannot be recovered" : "NTFS compression unit size not supported";
        r.status = classify(Verification::Unsupported, r.avail, &e, &r.confidence, &r.basis);
        r.verdict = Verification::Unsupported;
        return r;
    }
    if (e.size == 0) { r.avail.complete = true; r.note = "empty file"; return finish(Verification::NoValidator); }
    if (!e.resident && e.extents.empty()) {
        r.avail.size = e.size; r.avail.complete = true; // mapped = 0
        r.note = "no data location";
        return finish(Verification::Unreadable);
    }
    FileType t = type_from_extension(e.name);
    ExtentSource src(vol, e);
    src.set_tolerant(true);

    if (deep || e.size <= 64 * 1024) {
        // Full analysis: every byte is read and measured, then the format is validated.
        r.avail = analyze_availability(vol, e);
        if (r.avail.device_gone) throw IoError(IoStatus::DeviceGone, 0, 0, "device removed");
        Validation v = validate_file(t, src, e.size);
        r.detected = v.type;
        r.note = v.note;
        if (v.verdict == Verification::NoValidator && t == FileType::Unknown) r.note = "no validator for this file type";
        if (e.assumed_contiguous) r.note += std::string(r.note.empty() ? "" : "; ") + "cluster chain reconstructed (contiguous assumption)";
        if (r.avail.readable_nonzero == 0 && r.avail.sparse == 0 && r.avail.zero_bytes > 0) {
            r.note = "data reads as zeros: blocks were most likely trimmed by the SSD and are permanently lost";
            return finish(Verification::Zeroed);
        }
        return finish(v.verdict);
    }

    // Quick check (large files during Quick Scan): header plus samples only.
    size_t head = size_t(std::min<uint64_t>(e.size, 64 * 1024));
    std::vector<uint8_t> buf(head);
    if (!src.read(0, buf.data(), head)) {
        if (src.device_gone()) throw IoError(IoStatus::DeviceGone, 0, 0, "device removed");
        r.verdict = Verification::Unreadable; r.note = "read error in file data";
        return r;
    }
    bool zero = all_zero(buf.data(), head);
    if (zero) {
        for (uint64_t at : {e.size / 2, e.size > 4096 ? e.size - 4096 : 0}) {
            size_t k = size_t(std::min<uint64_t>(4096, e.size - at));
            std::vector<uint8_t> b2(k);
            if (src.read(at, b2.data(), k) && !all_zero(b2.data(), k)) { zero = false; break; }
        }
    }
    if (zero) {
        r.verdict = Verification::Zeroed;
        r.status = RecoveryStatus::ZeroFilled; // provisional: start, middle and end are zeros
        r.note = "data reads as zeros: blocks were most likely trimmed by the SSD and are permanently lost";
        r.basis = "sampled start, middle and end are all zeros (run Verify for a full measurement)";
        return r;
    }
    MemorySource ms(buf.data(), buf.size());
    Validation v = validate_file(t, ms, head);
    if (v.verdict == Verification::Truncated) { v.verdict = Verification::HeaderValid; v.note = "header verified; run Verify (deep) for a full check"; }
    r.detected = v.type;
    r.verdict = v.verdict;
    r.confidence = 0;
    r.note = v.note;
    if (v.verdict == Verification::Mismatch) {
        r.status = RecoveryStatus::Corrupted;
        r.basis = "file header does not match the file type (likely overwritten)";
    } else {
        r.status = RecoveryStatus::NotAnalyzed;
        r.basis = "quick header check only; run Verify (deep) to measure all data";
    }
    if (e.alloc_conflict) r.note += std::string(r.note.empty() ? "" : "; ") + "some clusters were reused by other files";
    return r;
}

RecoverResult write_recovered(Source& src, uint64_t size, const std::string& dest_dir, const std::string& file_name,
                              FileType type, const ProgressFn& progress) {
    RecoverResult res;
    if (!make_dirs(dest_dir)) { res.error = "cannot create destination folder"; return res; }
    std::string name = sanitize_file_name(file_name);
    std::string final_path = unique_path(dest_dir, name);
    std::string tmp = final_path + ".arshpart";
    std::string err;
    auto out = OutFile::create_new(tmp, &err);
    if (!out) {
        tmp = unique_path(dest_dir, name + ".arshpart");
        out = OutFile::create_new(tmp, &err);
        if (!out) { res.error = err; return res; }
    }
    Sha256 sh;
    std::vector<uint8_t> buf(1u << 20);
    uint64_t done = 0;
    bool cancelled = false;
    while (done < size) {
        size_t n = size_t(std::min<uint64_t>(buf.size(), size - done));
        if (!src.read(done, buf.data(), n)) {
            out->close();
            remove_file(tmp);
            res.error = "source read failed (device removed or data unavailable)";
            return res;
        }
        if (!out->append(buf.data(), n)) {
            out->close();
            remove_file(tmp);
            res.error = "write to destination failed (disk full?)";
            return res;
        }
        sh.update(buf.data(), n);
        for (size_t o = 0; o < n; o += 512) {
            size_t k = std::min<size_t>(512, n - o);
            if (all_zero(buf.data() + o, k)) res.zero_bytes += k;
        }
        done += n;
        if (progress && !progress(done, size)) { cancelled = true; break; }
    }
    out->flush();
    out->close();
    if (cancelled) { remove_file(tmp); res.error = "cancelled"; return res; }
    res.sha256 = sh.finish_hex();
    res.bytes_written = done;

    // Read the written file back and compare hashes.
    {
        FileSource fs(tmp);
        Sha256 v;
        uint64_t got = 0;
        bool ok = fs.ok() && fs.size() == size;
        while (ok && got < size) {
            size_t n = size_t(std::min<uint64_t>(buf.size(), size - got));
            if (!fs.read(got, buf.data(), n)) { ok = false; break; }
            v.update(buf.data(), n);
            got += n;
        }
        res.hash_verified = ok && v.finish_hex() == res.sha256;
        if (!res.hash_verified) {
            remove_file(tmp);
            res.error = "verification failed: data read back from the destination does not match";
            return res;
        }
        Validation val = validate_file(type == FileType::TXT ? FileType::TXT : type, fs, size);
        res.verdict = type == FileType::Unknown && val.verdict == Verification::NoValidator ? Verification::NoValidator : val.verdict;
        res.note = val.note;
    }
    // Never present an all-zero output as a recovered file: there is no data in it.
    if (size > 0 && res.zero_bytes == size) {
        remove_file(tmp);
        res.status = RecoveryStatus::ZeroFilled;
        res.error = "no data: every byte reads as zero (erased by SSD TRIM or unreadable); no file was written";
        return res;
    }
    // Rename into place without replacing anything that appeared meanwhile.
    for (int i = 0; i < 50; ++i) {
        if (rename_no_replace(tmp, final_path)) { res.output_path = final_path; res.ok = true; return res; }
        final_path = unique_path(dest_dir, name);
    }
    res.output_path = tmp;
    res.ok = true;
    res.note += " (left with .arshpart extension: could not rename)";
    return res;
}

// Status of a written file, from what was actually streamed and validated.
static RecoveryStatus output_status(RecoverResult& r, uint64_t size, const FsEntry* e) {
    Availability a;
    a.size = size;
    a.mapped = size;
    a.complete = true;
    a.unreadable = r.unreadable_bytes;
    a.zero_bytes = r.zero_bytes > r.unreadable_bytes ? r.zero_bytes - r.unreadable_bytes : 0;
    a.readable_nonzero = size > r.zero_bytes ? size - r.zero_bytes : 0;
    a.zero_regions = a.zero_bytes ? 1 : 0;
    int conf = 0;
    std::string basis;
    RecoveryStatus st = classify(r.verdict, a, e, &conf, &basis);
    if (!basis.empty()) r.note = r.note.empty() ? basis : r.note + "; " + basis;
    return st;
}

RecoverResult recover_entry(BlockDevice& vol, const FsEntry& e, const std::string& dest_dir, const std::string& file_name,
                            const ProgressFn& progress) {
    if (e.is_dir) { RecoverResult r; r.error = "is a directory"; return r; }
    if (e.size_unknown) { RecoverResult r; r.error = "only the name survives; there is no data to recover"; r.status = RecoveryStatus::MetadataOnly; return r; }
    if (e.encrypted) { RecoverResult r; r.error = "encrypted data cannot be decrypted"; return r; }
    if (e.compressed && !e.compression_unit && !e.resident) { RecoverResult r; r.error = "NTFS compression unit size not supported"; return r; }
    ExtentSource src(vol, e);
    src.set_tolerant(true);
    RecoverResult r = write_recovered(src, e.size, dest_dir, file_name, type_from_extension(e.name), progress);
    if (src.device_gone()) { r.ok = false; r.error = "source device was removed"; }
    r.unreadable_bytes = src.unreadable_bytes();
    if (r.ok && r.unreadable_bytes)
        r.note = std::to_string(r.unreadable_bytes) + " bytes were unreadable and zero-filled; " + r.note;
    if (r.ok) r.status = output_status(r, e.size, &e);
    return r;
}

RecoverResult recover_range(BlockDevice& dev, uint64_t offset, uint64_t length, FileType type, const std::string& dest_dir,
                            const std::string& file_name, const ProgressFn& progress) {
    RecoverResult r;
    if (!range_within(offset, length, dev.size())) { r.error = "range outside device"; return r; }
    TolerantDeviceSource src(dev, offset, length);
    r = write_recovered(src, length, dest_dir, file_name, type, progress);
    if (src.gone) { r.ok = false; r.error = "source device was removed"; }
    r.unreadable_bytes = src.unreadable;
    if (r.ok && r.unreadable_bytes)
        r.note = std::to_string(r.unreadable_bytes) + " bytes were unreadable and zero-filled; " + r.note;
    if (r.ok) r.status = output_status(r, length, nullptr);
    return r;
}

} // namespace arsh
