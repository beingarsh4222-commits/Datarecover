#include "carver.hpp"
#include "../common/checked.hpp"
#include "../common/sha256.hpp"
#include <algorithm>
#include <cstring>
#include <map>

namespace arsh {

namespace {

bool wanted(const CarveOptions& o, FileType t) {
    if (t == FileType::TXT) return o.include_text;
    if (o.types.empty()) return true;
    if (o.types.count(t)) return true;
    // Container refinements: asking for DOCX means scanning ZIP headers etc.
    switch (t) {
    case FileType::ZIP: return o.types.count(FileType::DOCX) || o.types.count(FileType::XLSX) || o.types.count(FileType::PPTX);
    case FileType::OLE: return o.types.count(FileType::DOC) || o.types.count(FileType::XLS) || o.types.count(FileType::PPT);
    case FileType::MOV: return o.types.count(FileType::MP4) > 0;
    case FileType::MP4: return o.types.count(FileType::MOV) > 0;
    default: return false;
    }
}

bool refined_wanted(const CarveOptions& o, FileType t) {
    if (o.types.empty()) return t != FileType::TXT || o.include_text;
    if (o.types.count(t)) return true;
    if (t == FileType::OLE || t == FileType::ZIP) return true; // generic container: keep
    if (t == FileType::MOV || t == FileType::MP4) return o.types.count(FileType::MOV) || o.types.count(FileType::MP4);
    return false;
}

// Strong signatures used to detect that a carved range runs into another file.
bool strong_header(const uint8_t* h) {
    static const uint8_t png[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    static const uint8_t ole[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
    static const uint8_t sz[6] = {'7', 'z', 0xBC, 0xAF, 0x27, 0x1C};
    return (h[0] == 0xFF && h[1] == 0xD8 && h[2] == 0xFF && (h[3] == 0xE0 || h[3] == 0xE1)) ||
           std::memcmp(h, png, 8) == 0 || std::memcmp(h, ole, 8) == 0 || std::memcmp(h, sz, 6) == 0 ||
           std::memcmp(h, "%PDF-1.", 7) == 0 || std::memcmp(h, "Rar!\x1A\x07", 6) == 0 ||
           (std::memcmp(h, "PK\x03\x04", 4) == 0 && h[4] >= 10 && h[4] <= 63 && h[5] == 0);
}

int clamp_conf(int c) { return std::max(0, std::min(100, c)); }

} // namespace

CarveStats carve(BlockDevice& dev, const CarveOptions& opt, const ProgressFn& progress, const FoundFn& found) {
    CarveStats st;
    const uint64_t dev_end = std::min(opt.end, dev.size());
    const uint32_t align = std::max<uint32_t>(opt.alignment, 512);
    uint64_t pos = opt.start - opt.start % align;
    std::vector<uint8_t> buf(std::max<uint32_t>(opt.chunk, align));
    std::map<std::string, uint64_t> hashes;
    uint64_t skip_until = pos;
    uint64_t next_id = 1;

    while (pos < dev_end) {
        if (progress && !progress(pos, dev_end)) { st.cancelled = true; break; }
        size_t n = size_t(std::min<uint64_t>(buf.size(), dev_end - pos));
        IoResult r = dev.read_at(pos, buf.data(), n);
        if (r.status == IoStatus::DeviceGone) throw IoError(r.status, pos, r.os_error, "device removed during deep scan");
        std::vector<bool> bad;
        if (r.status != IoStatus::Ok || r.bytes != n) {
            // Fall back to sector-by-sector reads; unreadable sectors are skipped.
            bad.assign(n / align + 1, false);
            for (size_t o = 0; o < n; o += align) {
                size_t k = std::min<size_t>(align, n - o);
                IoResult rr = dev.read_at(pos + o, buf.data() + o, k);
                if (rr.status == IoStatus::DeviceGone) throw IoError(rr.status, pos + o, rr.os_error, "device removed during deep scan");
                if (rr.status != IoStatus::Ok || rr.bytes != k) { bad[o / align] = true; std::memset(buf.data() + o, 0, k); ++st.unreadable_sectors; }
            }
        }
        for (size_t o = 0; o + 16 <= n; o += align) {
            uint64_t abs = pos + o;
            if (abs < skip_until) continue;
            if (!bad.empty() && bad[o / align]) continue;
            const uint8_t* h = buf.data() + o;
            FileType t = match_signature(h, std::min<size_t>(n - o, 64));
            if (t == FileType::Unknown && opt.include_text) {
                // A text file starts on a sector whose bytes are text and the
                // previous sector is not text (we only look at the start).
                bool txt = true;
                for (size_t i = 0; i < std::min<size_t>(64, n - o); ++i) {
                    uint8_t c = h[i];
                    if (c == 0 || (c < 0x20 && c != '\t' && c != '\n' && c != '\r')) { txt = false; break; }
                }
                if (txt && o >= align) {
                    const uint8_t* prev = h - align;
                    bool prev_text = prev[align - 1] != 0;
                    for (size_t i = align - 32; i < align && prev_text; ++i) if (prev[i] < 0x09) prev_text = false;
                    if (prev_text) txt = false;
                }
                if (txt) t = FileType::TXT;
            }
            if (t == FileType::Unknown || !wanted(opt, t)) continue;
            uint64_t maxlen = std::min<uint64_t>(default_max_size(t), dev_end - abs);
            DeviceSource src(dev, abs, dev_end - abs);
            Validation v = validate_file(t == FileType::OLE || t == FileType::ZIP || t == FileType::MP4 || t == FileType::MOV ? FileType::Unknown : t, src, maxlen);
            if (v.verdict == Verification::Mismatch || v.length == 0) continue;
            if (!refined_wanted(opt, v.type)) continue;

            CarvedFile cf;
            cf.id = next_id++;
            cf.type = v.type == FileType::Unknown ? t : v.type;
            cf.offset = abs;
            cf.length = v.length;
            cf.validation = v;

            // Fragmentation heuristic: another file's header inside the range.
            if (cf.length > align && cf.length <= (64ull << 20)) {
                std::vector<uint8_t> sec(16);
                for (uint64_t q = abs + align; q + 16 <= abs + cf.length; q += align) {
                    IoResult rr = dev.read_at(q, sec.data(), 16);
                    if (rr.status == IoStatus::Ok && rr.bytes == 16 && strong_header(sec.data())) {
                        // Containers legitimately embed files (thumbnails in
                        // JPEG, images in DOCX); only flag uncertain results.
                        if (cf.validation.verdict != Verification::StructureValid) {
                            cf.overlaps_other_header = true;
                            cf.validation.fragmented = true;
                            cf.validation.confidence = clamp_conf(cf.validation.confidence - 25);
                            cf.validation.note += (cf.validation.note.empty() ? "" : "; ") +
                                                  std::string("another file header found inside the range at +") +
                                                  std::to_string(q - abs) + " (fragmented or overwritten)";
                        }
                        break;
                    }
                }
            }
            if (opt.hash && cf.length <= opt.hash_limit) {
                Sha256 sh;
                std::vector<uint8_t> hb(1u << 20);
                bool ok = true;
                for (uint64_t q = 0; q < cf.length && ok;) {
                    size_t k = size_t(std::min<uint64_t>(hb.size(), cf.length - q));
                    IoResult rr = dev.read_at(abs + q, hb.data(), k);
                    if (rr.status == IoStatus::DeviceGone) throw IoError(rr.status, abs + q, rr.os_error, "device removed");
                    if (rr.status != IoStatus::Ok || rr.bytes != k) { ok = false; break; }
                    sh.update(hb.data(), k);
                    q += k;
                }
                if (ok) {
                    cf.sha256 = sh.finish_hex();
                    auto it = hashes.find(cf.sha256);
                    if (it != hashes.end()) cf.duplicate_of = int64_t(it->second);
                    else hashes.emplace(cf.sha256, cf.id);
                }
            }
            ++st.found;
            if (found) found(cf);
            if (opt.skip_inside_valid && v.verdict == Verification::StructureValid && !cf.validation.fragmented) {
                uint64_t end = checked_add(abs, cf.length);
                skip_until = div_round_up(end, align) * align;
            }
        }
        // Chunks are multiples of the alignment, so every aligned position is
        // examined exactly once. Validators read past the chunk on their own.
        pos += n;
        st.bytes_scanned = pos - opt.start;
        st.next_offset = pos;
    }
    if (!st.cancelled) { st.next_offset = dev_end; if (progress) progress(dev_end, dev_end); }
    return st;
}

} // namespace arsh
