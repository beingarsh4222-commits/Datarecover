#include "recovery.hpp"
#include "../carve/source.hpp"
#include "../common/bytes.hpp"
#include "../common/sha256.hpp"
#include "../platform/fileio.hpp"
#include <algorithm>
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

VerifyResult verify_entry(BlockDevice& vol, const FsEntry& e, bool deep) {
    VerifyResult r;
    if (e.is_dir) { r.verdict = Verification::NoValidator; r.note = "directory"; return r; }
    if (e.compressed || e.encrypted) {
        r.verdict = Verification::Unsupported;
        r.note = e.compressed ? "NTFS compression is not supported for raw recovery" : "EFS-encrypted data cannot be recovered";
        return r;
    }
    if (e.size == 0) { r.verdict = Verification::NoValidator; r.note = "empty file"; r.confidence = 100; return r; }
    if (!e.resident && e.extents.empty()) { r.verdict = Verification::Unreadable; r.note = "no data location"; return r; }

    ExtentSource src(vol, e);
    // Sample the start, middle and end: all-zero data is the signature of
    // SSD TRIM (deleted blocks read back as zeros).
    size_t head = size_t(std::min<uint64_t>(e.size, 64 * 1024));
    std::vector<uint8_t> buf(head);
    if (!src.read(0, buf.data(), head)) {
        if (src.device_gone()) throw IoError(IoStatus::DeviceGone, 0, 0, "device removed");
        r.verdict = Verification::Unreadable; r.note = "read error in file data"; return r;
    }
    bool zero = all_zero(buf.data(), head);
    if (zero && e.size > head) {
        for (uint64_t at : {e.size / 2, e.size > 4096 ? e.size - 4096 : 0}) {
            size_t k = size_t(std::min<uint64_t>(4096, e.size - at));
            std::vector<uint8_t> b2(k);
            if (src.read(at, b2.data(), k) && !all_zero(b2.data(), k)) { zero = false; break; }
        }
    }
    if (zero) {
        r.verdict = Verification::Zeroed;
        r.note = "data reads as zeros: blocks were most likely trimmed by the SSD and are permanently lost";
        return r;
    }
    FileType t = type_from_extension(e.name);
    MemorySource ms(buf.data(), buf.size());
    Validation v;
    if (deep) v = validate_file(t, src, e.size);
    else {
        // Fast check: signature only (the validator on the first 64 KiB).
        v = validate_file(t, ms, head);
        if (v.verdict == Verification::Truncated && head < e.size) {
            v.verdict = Verification::HeaderValid;
            v.confidence = 60;
            v.note = "header verified; full structure checked during recovery";
        }
    }
    r.detected = v.type;
    r.verdict = v.verdict;
    r.confidence = v.confidence;
    r.note = v.note;
    if (v.verdict == Verification::NoValidator && t == FileType::Unknown) { r.confidence = 40; r.note = "no validator for this file type; data is readable and non-zero"; }
    if (e.alloc_conflict) {
        r.confidence = std::min(r.confidence, 30);
        r.note = (r.note.empty() ? "" : r.note + "; ") + "some clusters were reused by other files";
        if (r.verdict == Verification::StructureValid) r.verdict = Verification::HeaderValid;
    }
    if (e.assumed_contiguous && r.verdict == Verification::StructureValid)
        r.note = (r.note.empty() ? "" : r.note + "; ") + "cluster chain was reconstructed (contiguous assumption)";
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

RecoverResult recover_entry(BlockDevice& vol, const FsEntry& e, const std::string& dest_dir, const std::string& file_name,
                            const ProgressFn& progress) {
    if (e.is_dir) { RecoverResult r; r.error = "is a directory"; return r; }
    if (e.compressed || e.encrypted) { RecoverResult r; r.error = "compressed/encrypted NTFS data is not supported"; return r; }
    ExtentSource src(vol, e);
    src.set_tolerant(true);
    RecoverResult r = write_recovered(src, e.size, dest_dir, file_name, type_from_extension(e.name), progress);
    if (src.device_gone()) { r.ok = false; r.error = "source device was removed"; }
    r.unreadable_bytes = src.unreadable_bytes();
    if (r.ok && r.unreadable_bytes)
        r.note = std::to_string(r.unreadable_bytes) + " bytes were unreadable and zero-filled; " + r.note;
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
    return r;
}

} // namespace arsh
