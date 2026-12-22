// Format-specific validators. Each one walks the real internal structure of
// the format (markers, chunks, boxes, headers, CRCs) to (a) confirm the data
// really is that format and (b) determine where the file ends.
#include "formats.hpp"
#include "../common/bytes.hpp"
#include "../common/crc32.hpp"
#include "../common/inflate.hpp"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <set>

namespace arsh {

namespace {
struct TypeInfo { FileType t; const char* ext; const char* label; uint64_t max; };
const TypeInfo kTypes[] = {
    {FileType::Unknown, "bin", "Unknown", 0},
    {FileType::JPG, "jpg", "JPEG image", 64ull << 20},
    {FileType::PNG, "png", "PNG image", 128ull << 20},
    {FileType::GIF, "gif", "GIF image", 64ull << 20},
    {FileType::BMP, "bmp", "Bitmap image", 256ull << 20},
    {FileType::TIFF, "tif", "TIFF image", 512ull << 20},
    {FileType::PDF, "pdf", "PDF document", 128ull << 20},
    {FileType::DOC, "doc", "Word 97-2003 document", 256ull << 20},
    {FileType::XLS, "xls", "Excel 97-2003 workbook", 256ull << 20},
    {FileType::PPT, "ppt", "PowerPoint 97-2003 presentation", 512ull << 20},
    {FileType::OLE, "ole", "OLE compound file", 256ull << 20},
    {FileType::DOCX, "docx", "Word document", 1ull << 30},
    {FileType::XLSX, "xlsx", "Excel workbook", 1ull << 30},
    {FileType::PPTX, "pptx", "PowerPoint presentation", 2ull << 30},
    {FileType::ZIP, "zip", "ZIP archive", 4ull << 30},
    {FileType::RAR, "rar", "RAR archive", 4ull << 30},
    {FileType::SEVENZ, "7z", "7-Zip archive", 4ull << 30},
    {FileType::MP4, "mp4", "MP4 video", 16ull << 30},
    {FileType::MOV, "mov", "QuickTime video", 16ull << 30},
    {FileType::AVI, "avi", "AVI video", 4ull << 30},
    {FileType::MKV, "mkv", "Matroska video", 16ull << 30},
    {FileType::MP3, "mp3", "MP3 audio", 64ull << 20},
    {FileType::WAV, "wav", "WAV audio", 4ull << 30},
    {FileType::TXT, "txt", "Text file", 16ull << 20},
};

Validation make(FileType t, Verification v, uint64_t len, int conf, const std::string& note = {}) {
    Validation r;
    r.type = t; r.verdict = v; r.length = len; r.confidence = conf; r.note = note;
    return r;
}
Validation mismatch(FileType t, const std::string& why) { return make(t, Verification::Mismatch, 0, 0, why); }
Validation truncated(FileType t, uint64_t len, const std::string& why, bool frag = false) {
    Validation r = make(t, Verification::Truncated, len, frag ? 25 : 35, why);
    r.fragmented = frag;
    r.size_estimated = true;
    return r;
}

uint32_t be32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
uint16_t be16(const uint8_t* p) { return uint16_t((p[0] << 8) | p[1]); }
uint16_t le16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }
uint64_t le64(const uint8_t* p) { return uint64_t(le32(p)) | (uint64_t(le32(p + 4)) << 32); }
uint64_t be64(const uint8_t* p) { return (uint64_t(be32(p)) << 32) | be32(p + 4); }

// ---------------------------------------------------------------- image decoding checks
// These decode the compressed pixel data (without producing pixels) to prove
// that it is complete and consistent. A file whose headers look right but
// whose image data was zeroed, overwritten or cut is reported as Corrupted.

namespace img {

struct JpegHuff { uint8_t bits[17] = {}; uint8_t vals[256] = {}; int maxcode[18] = {}; int valptr[17] = {}; int mincode[17] = {}; bool ok = false; };

void jpeg_build(JpegHuff& h) {
    int code = 0, k = 0;
    for (int l = 1; l <= 16; ++l) {
        h.valptr[l] = k;
        h.mincode[l] = code;
        code += h.bits[l];
        k += h.bits[l];
        h.maxcode[l] = h.bits[l] ? code - 1 : -1;
        code <<= 1;
    }
    h.maxcode[17] = INT32_MAX;
    h.ok = true;
}

class JpegBits {
public:
    JpegBits(BufferedSource& s, uint64_t pos, uint64_t end) : s_(s), pos_(pos), end_(end) {}
    // Returns -1 at a marker / end of data.
    int bit() {
        if (cnt_ == 0) {
            if (marker_) return -1;
            if (pos_ >= end_) { marker_ = true; return -1; }
            const uint8_t* p = s_.peek(pos_, 1);
            if (!p) { marker_ = true; return -1; }
            uint8_t b = *p;
            if (b == 0xFF) {
                const uint8_t* q = s_.peek(pos_ + 1, 1);
                if (!q) { marker_ = true; return -1; }
                if (*q == 0x00) { pos_ += 2; }
                else if (*q == 0xFF) { ++pos_; return bit(); }
                else { marker_ = true; marker_pos_ = pos_; return -1; }
            } else {
                ++pos_;
            }
            cur_ = b; cnt_ = 8;
        }
        --cnt_;
        return (cur_ >> cnt_) & 1;
    }
    bool bits(int n, int& v) { v = 0; for (int i = 0; i < n; ++i) { int b = bit(); if (b < 0) return false; v = (v << 1) | b; } return true; }
    bool decode(const JpegHuff& h, int& sym) {
        int code = 0;
        for (int l = 1; l <= 16; ++l) {
            int b = bit();
            if (b < 0) return false;
            code = (code << 1) | b;
            if (h.maxcode[l] >= 0 && code <= h.maxcode[l] && code >= h.mincode[l]) {
                int idx = h.valptr[l] + code - h.mincode[l];
                if (idx < 0 || idx > 255) return false;
                sym = h.vals[idx];
                return true;
            }
        }
        return false; // no code of any length matches: invalid data
    }
    // After a restart interval / scan: drop padding bits, expect a marker.
    bool at_marker(uint8_t& m, uint64_t& mpos) {
        cnt_ = 0;
        if (!marker_) {
            // Skip fill bytes; the next byte must start a marker.
            const uint8_t* p = s_.peek(pos_, 2);
            if (!p || p[0] != 0xFF) return false;
            marker_pos_ = pos_;
        }
        uint64_t q = marker_pos_;
        while (true) {
            const uint8_t* p = s_.peek(q, 2);
            if (!p || p[0] != 0xFF) return false;
            if (p[1] == 0xFF) { ++q; continue; }
            m = p[1]; mpos = q;
            return true;
        }
    }
    void restart_after(uint64_t mpos) { pos_ = mpos + 2; cnt_ = 0; marker_ = false; }
    uint64_t pos() const { return pos_; }

private:
    BufferedSource& s_;
    uint64_t pos_, end_;
    uint8_t cur_ = 0;
    int cnt_ = 0;
    bool marker_ = false;
    uint64_t marker_pos_ = 0;
};

// Baseline/extended sequential JPEG: decodes every MCU of every scan.
// Returns an empty string on success, otherwise what is wrong.
std::string jpeg_check(BufferedSource& s, uint64_t len, bool& progressive) {
    progressive = false;
    JpegHuff dc[4], ac[4];
    struct Comp { int id = 0, h = 1, v = 1; } comps[4];
    int ncomp = 0, width = 0, height = 0, hmax = 1, vmax = 1, restart = 0;
    bool frame = false;
    uint64_t pos = 2;
    int scans = 0;
    while (pos + 2 <= len) {
        const uint8_t* p = s.peek(pos, 2);
        if (!p) return "read error";
        if (p[0] != 0xFF) return "marker expected at offset " + std::to_string(pos);
        uint8_t m = p[1];
        if (m == 0xFF) { ++pos; continue; }
        if (m == 0xD9) return scans ? std::string() : "no scan decoded";
        if (pos + 4 > len || !(p = s.peek(pos, 4))) return "segment header cut off";
        uint16_t sl = be16(p + 2);
        if (sl < 2) return "bad segment length";
        std::vector<uint8_t> seg(sl - 2);
        if (!seg.empty() && !s.read(pos + 4, seg.data(), seg.size())) return "read error";
        uint64_t next = pos + 2 + sl;
        if (m == 0xC2 || m == 0xC3 || (m >= 0xC5 && m <= 0xCF && m != 0xC8 && m != 0xCC)) { progressive = true; return {}; }
        if (m == 0xC0 || m == 0xC1) {
            if (seg.size() < 6) return "SOF too short";
            height = be16(&seg[1]); width = be16(&seg[3]); ncomp = seg[5];
            if (ncomp < 1 || ncomp > 4 || seg.size() < 6u + 3u * size_t(ncomp) || width == 0) return "SOF invalid";
            if (height == 0) return "image height 0 (DNL) not supported";
            for (int i = 0; i < ncomp; ++i) {
                comps[i].id = seg[6 + 3 * i];
                comps[i].h = seg[7 + 3 * i] >> 4; comps[i].v = seg[7 + 3 * i] & 15;
                if (comps[i].h < 1 || comps[i].h > 4 || comps[i].v < 1 || comps[i].v > 4) return "bad sampling factors";
                hmax = std::max(hmax, comps[i].h); vmax = std::max(vmax, comps[i].v);
            }
            frame = true;
        } else if (m == 0xC4) {
            size_t q = 0;
            while (q < seg.size()) {
                uint8_t tc = seg[q] >> 4, th = seg[q] & 15;
                if (tc > 1 || th > 3 || q + 17 > seg.size()) return "DHT invalid";
                JpegHuff& h = tc ? ac[th] : dc[th];
                h = JpegHuff{};
                int total = 0;
                for (int l = 1; l <= 16; ++l) { h.bits[l] = seg[q + l]; total += h.bits[l]; }
                if (total > 256 || q + 17 + size_t(total) > seg.size()) return "DHT invalid";
                std::memcpy(h.vals, &seg[q + 17], size_t(total));
                jpeg_build(h);
                q += 17 + size_t(total);
            }
        } else if (m == 0xDD) {
            if (seg.size() < 2) return "DRI invalid";
            restart = be16(&seg[0]);
        } else if (m == 0xDA) {
            if (!frame) return "scan before frame header";
            if (seg.empty()) return "SOS invalid";
            int ns = seg[0];
            if (ns < 1 || ns > 4 || seg.size() < 1u + 2u * size_t(ns)) return "SOS invalid";
            struct SC { int ci, td, ta; } sc[4];
            for (int i = 0; i < ns; ++i) {
                int cid = seg[1 + 2 * i], ci = -1;
                for (int k = 0; k < ncomp; ++k) if (comps[k].id == cid) ci = k;
                if (ci < 0) return "scan references unknown component";
                sc[i] = {ci, seg[2 + 2 * i] >> 4, seg[2 + 2 * i] & 15};
                if (sc[i].td > 3 || sc[i].ta > 3 || !dc[sc[i].td].ok || !ac[sc[i].ta].ok) return "scan uses missing Huffman table";
            }
            // Number of MCUs and blocks per MCU.
            uint64_t mcux, mcuy;
            int blocks_per[4];
            if (ns == 1) {
                const Comp& c = comps[sc[0].ci];
                int cw = (width * c.h + hmax - 1) / hmax, chh = (height * c.v + vmax - 1) / vmax;
                mcux = uint64_t((cw + 7) / 8); mcuy = uint64_t((chh + 7) / 8);
                blocks_per[0] = 1;
            } else {
                mcux = uint64_t((width + 8 * hmax - 1) / (8 * hmax));
                mcuy = uint64_t((height + 8 * vmax - 1) / (8 * vmax));
                for (int i = 0; i < ns; ++i) blocks_per[i] = comps[sc[i].ci].h * comps[sc[i].ci].v;
            }
            uint64_t total = mcux * mcuy;
            if (total > (1ull << 26)) return "image too large to check";
            JpegBits br(s, next, len);
            int pred[4] = {0, 0, 0, 0};
            int rst_expect = 0;
            for (uint64_t mcu = 0; mcu < total; ++mcu) {
                if (restart && mcu && mcu % uint64_t(restart) == 0) {
                    uint8_t mk; uint64_t mp;
                    if (!br.at_marker(mk, mp) || mk != 0xD0 + rst_expect)
                        return "restart marker missing in scan data at MCU " + std::to_string(mcu) + " (data damaged)";
                    rst_expect = (rst_expect + 1) & 7;
                    br.restart_after(mp);
                    std::fill(pred, pred + 4, 0);
                }
                for (int i = 0; i < ns; ++i) {
                    for (int b = 0; b < blocks_per[i]; ++b) {
                        int t, v;
                        if (!br.decode(dc[sc[i].td], t) || t > 11 || !br.bits(t, v))
                            return "invalid or missing image data at MCU " + std::to_string(mcu) + " of " + std::to_string(total);
                        for (int k = 1; k < 64;) {
                            int rs;
                            if (!br.decode(ac[sc[i].ta], rs))
                                return "invalid or missing image data at MCU " + std::to_string(mcu) + " of " + std::to_string(total);
                            int r = rs >> 4, sz = rs & 15;
                            if (sz == 0) { if (r == 15) { k += 16; continue; } break; }
                            k += r;
                            if (k > 63 || !br.bits(sz, v)) return "invalid coefficient data at MCU " + std::to_string(mcu);
                            ++k;
                        }
                    }
                }
            }
            uint8_t mk; uint64_t mp;
            if (!br.at_marker(mk, mp)) return "image data does not end at a marker (extra or damaged data)";
            ++scans;
            pos = mp;
            continue;
        }
        pos = next;
    }
    return "end of image not reached";
}

// PNG: inflates the concatenated IDAT stream and checks every scanline's
// filter byte and the exact decompressed size.
std::string png_check(BufferedSource& s, uint64_t len) {
    const uint8_t* ih = s.peek(16, 13);
    if (!ih) return "IHDR unreadable";
    uint32_t w = be32(ih), h = be32(ih + 4);
    int depth = ih[8], ctype = ih[9], interlace = ih[12];
    int chans = ctype == 0 ? 1 : ctype == 2 ? 3 : ctype == 3 ? 1 : ctype == 4 ? 2 : ctype == 6 ? 4 : 0;
    if (!chans || w == 0 || h == 0 || !(depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16)) return "IHDR invalid";
    uint64_t bpp_bits = uint64_t(chans) * uint64_t(depth);
    auto raw_size = [&](uint64_t pw, uint64_t ph) { return pw && ph ? ph * (1 + (pw * bpp_bits + 7) / 8) : 0; };
    uint64_t expect = 0;
    if (interlace == 0) expect = raw_size(w, h);
    else {
        static const int sx[7] = {0, 4, 0, 2, 0, 1, 0}, sy[7] = {0, 0, 4, 0, 2, 0, 1}, dx[7] = {8, 8, 4, 4, 2, 2, 1}, dy[7] = {8, 8, 8, 4, 4, 2, 2};
        for (int p = 0; p < 7; ++p)
            expect += raw_size((w + uint64_t(dx[p]) - 1 - uint64_t(sx[p])) / uint64_t(dx[p]) * (w > uint64_t(sx[p])),
                               (h + uint64_t(dy[p]) - 1 - uint64_t(sy[p])) / uint64_t(dy[p]) * (h > uint64_t(sy[p])));
    }
    if (expect == 0 || expect > (512ull << 20)) return "image too large to check";
    std::vector<uint8_t> z;
    uint64_t pos = 8;
    while (pos + 12 <= len) {
        const uint8_t* c = s.peek(pos, 8);
        if (!c) return "read error";
        uint32_t cl = be32(c);
        if (std::memcmp(c + 4, "IDAT", 4) == 0) {
            if (z.size() + cl > (256ull << 20)) return "image data too large to check";
            size_t o = z.size();
            z.resize(o + cl);
            if (cl && !s.read(pos + 8, z.data() + o, cl)) return "read error";
        }
        if (std::memcmp(c + 4, "IEND", 4) == 0) break;
        pos += 12ull + cl;
    }
    if (z.size() < 2) return "no image data (IDAT) present";
    if ((z[0] & 0x0F) != 8 || ((uint32_t(z[0]) << 8) | z[1]) % 31 != 0) return "image data stream header invalid";
    std::vector<uint8_t> out;
    InflateStatus st = inflate_raw(z.data() + 2, z.size() - 2, out, size_t(expect) + 1);
    if (st != InflateStatus::Ok) return std::string("image data cannot be decompressed: ") + inflate_status_name(st);
    if (out.size() != expect)
        return "image data holds " + std::to_string(out.size()) + " bytes, " + std::to_string(expect) + " expected (incomplete image)";
    if (interlace == 0) {
        uint64_t stride = 1 + (uint64_t(w) * bpp_bits + 7) / 8;
        for (uint64_t r = 0; r < h; ++r)
            if (out[size_t(r * stride)] > 4) return "invalid scanline filter in row " + std::to_string(r);
    }
    return {};
}

// GIF: LZW-decodes every frame and checks that it yields all its pixels.
std::string gif_check(BufferedSource& s, uint64_t len) {
    const uint8_t* p = s.peek(0, 13);
    if (!p) return "header unreadable";
    uint64_t pos = 13;
    if (p[10] & 0x80) pos += 3ull * (1ull << ((p[10] & 7) + 1));
    int frames = 0;
    std::vector<uint8_t> data;
    while (pos < len) {
        const uint8_t* b = s.peek(pos, 1);
        if (!b) return "read error";
        if (*b == 0x3B) return frames ? std::string() : "no image frames";
        if (*b == 0x21) {
            pos += 2;
            for (;;) { const uint8_t* n = s.peek(pos, 1); if (!n) return "read error"; pos += 1u + *n; if (*n == 0) break; }
            continue;
        }
        if (*b != 0x2C) return "invalid block";
        const uint8_t* d = s.peek(pos, 10);
        if (!d) return "read error";
        uint64_t fw = le16(d + 5), fh = le16(d + 7);
        pos += 10;
        if (d[9] & 0x80) pos += 3ull * (1ull << ((d[9] & 7) + 1));
        const uint8_t* mcs = s.peek(pos, 1);
        if (!mcs) return "read error";
        int min_code = *mcs;
        if (min_code < 2 || min_code > 8) return "invalid LZW code size";
        ++pos;
        data.clear();
        for (;;) {
            const uint8_t* n = s.peek(pos, 1);
            if (!n) return "read error";
            if (*n == 0) { ++pos; break; }
            size_t o = data.size();
            data.resize(o + *n);
            if (!s.read(pos + 1, data.data() + o, *n)) return "read error";
            pos += 1u + *n;
        }
        // LZW decode, counting output pixels only.
        const int clear = 1 << min_code, eoi = clear + 1;
        int size = min_code + 1, next = eoi + 1, prev = -1;
        std::vector<uint16_t> len_of(4096, 0);
        for (int i = 0; i < clear; ++i) len_of[size_t(i)] = 1;
        uint64_t pixels = 0, need = fw * fh;
        uint32_t acc = 0; int nbits = 0;
        size_t ip = 0;
        bool ended = false;
        while (!ended) {
            while (nbits < size && ip < data.size()) { acc |= uint32_t(data[ip++]) << nbits; nbits += 8; }
            if (nbits < size) break;
            int code = int(acc & ((1u << size) - 1));
            acc >>= size; nbits -= size;
            if (code == clear) { size = min_code + 1; next = eoi + 1; prev = -1; continue; }
            if (code == eoi) { ended = true; break; }
            int outlen;
            if (code < next && len_of[size_t(code)]) outlen = len_of[size_t(code)];
            else if (code == next && prev >= 0) outlen = len_of[size_t(prev)] + 1;
            else return "invalid LZW code in frame " + std::to_string(frames + 1) + " (image data damaged)";
            pixels += uint64_t(outlen);
            if (prev >= 0 && next < 4096) {
                len_of[size_t(next)] = uint16_t(len_of[size_t(prev)] + 1);
                ++next;
                if (next == (1 << size) && size < 12) ++size;
            }
            prev = code;
        }
        if (pixels < need)
            return "frame " + std::to_string(frames + 1) + " has " + std::to_string(pixels) + " of " + std::to_string(need) +
                   " pixels (image data incomplete)";
        ++frames;
    }
    return "trailer not found";
}

} // namespace img

// ---------------------------------------------------------------- JPEG
Validation v_jpeg(BufferedSource& s, uint64_t max) {
    const FileType T = FileType::JPG;
    const uint8_t* p = s.peek(0, 4);
    if (!p || p[0] != 0xFF || p[1] != 0xD8 || p[2] != 0xFF) return mismatch(T, "no JPEG SOI marker");
    uint64_t pos = 2;
    bool sof = false, sos = false;
    int guard = 0;
    while (pos + 2 <= max && guard++ < 100000) {
        p = s.peek(pos, 2);
        if (!p) return truncated(T, pos, "read error inside JPEG");
        if (p[0] != 0xFF)
            return sos ? truncated(T, pos, "marker structure broken after scan data (fragmented or overwritten)", true)
                       : truncated(T, pos, "JPEG header segments corrupted", true);
        uint8_t m = p[1];
        if (m == 0xFF) { ++pos; continue; }
        if (m == 0xD9) {
            uint64_t len = pos + 2;
            if (sof && sos) {
                bool progressive = false;
                std::string bad = img::jpeg_check(s, len, progressive);
                if (!bad.empty()) {
                    Validation r = make(T, Verification::Corrupted, len, 10, "JPEG image data: " + bad);
                    r.fragmented = true;
                    return r;
                }
                return progressive ? make(T, Verification::StructureValid, len, 90, "progressive JPEG: structure verified (image data not decoded)")
                                   : make(T, Verification::StructureValid, len, 97, "all image data decoded");
            }
            return make(T, Verification::HeaderValid, len, 55, "EOI found but frame/scan header missing");
        }
        if (m == 0xD8) return truncated(T, pos, "nested SOI marker (fragmented)", true);
        if ((m >= 0xD0 && m <= 0xD7) || m == 0x01) { pos += 2; continue; }
        const uint8_t* lp = s.peek(pos + 2, 2);
        if (!lp) return truncated(T, pos, "segment header beyond readable data");
        uint16_t seglen = be16(lp);
        if (seglen < 2) return truncated(T, pos, "invalid segment length", true);
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) sof = true;
        pos += 2 + uint64_t(seglen);
        if (m == 0xDA) {
            sos = true;
            // Entropy-coded data: skip to the next real marker.
            for (;;) {
                uint64_t q = s.find(pos, max, "\xFF", 1);
                if (q == UINT64_MAX) return truncated(T, max, "end of image not found within size limit");
                const uint8_t* mp = s.peek(q, 2);
                if (!mp) return truncated(T, q, "read error in scan data");
                uint8_t b = mp[1];
                if (b == 0x00 || (b >= 0xD0 && b <= 0xD7)) { pos = q + 2; continue; }
                if (b == 0xFF) { pos = q + 1; continue; }
                pos = q;
                break;
            }
        }
    }
    return truncated(T, std::min(pos, max), "end of image not found within size limit");
}

// ---------------------------------------------------------------- PNG
Validation v_png(BufferedSource& s, uint64_t max) {
    const FileType T = FileType::PNG;
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    const uint8_t* p = s.peek(0, 8);
    if (!p || std::memcmp(p, sig, 8) != 0) return mismatch(T, "no PNG signature");
    uint64_t pos = 8;
    bool first = true;
    std::vector<uint8_t> tmp;
    for (int guard = 0; guard < 1000000; ++guard) {
        const uint8_t* h = s.peek(pos, 8);
        if (!h) return truncated(T, pos, "chunk header beyond readable data");
        uint32_t len = be32(h);
        for (int i = 4; i < 8; ++i)
            if (!std::isalpha(h[i])) return truncated(T, pos, "invalid chunk type (fragmented or overwritten)", true);
        if (first && (std::memcmp(h + 4, "IHDR", 4) != 0 || len != 13)) return mismatch(T, "first chunk is not IHDR");
        first = false;
        if (len > 0x7FFFFFFFu) return truncated(T, pos, "invalid chunk length", true);
        uint64_t end = pos + 12 + len;
        if (end > max) return truncated(T, max, "chunk extends beyond size limit");
        uint32_t c = crc32(h + 4, 4);
        uint64_t o = pos + 8, left = len;
        while (left) {
            size_t n = size_t(std::min<uint64_t>(left, 1u << 18));
            tmp.resize(n);
            if (!s.read(o, tmp.data(), n)) return truncated(T, pos, "read error in chunk data");
            c = crc32(tmp.data(), n, c);
            o += n; left -= n;
        }
        const uint8_t* cp = s.peek(pos + 8 + len, 4);
        if (!cp) return truncated(T, pos, "missing chunk CRC");
        if (be32(cp) != c) {
            std::string t(reinterpret_cast<const char*>(h + 4), 4);
            return truncated(T, end, "CRC mismatch in " + t + " chunk at offset " + std::to_string(pos) +
                                         " (fragmented or overwritten)", true);
        }
        if (std::memcmp(h + 4, "IEND", 4) == 0) {
            std::string bad = img::png_check(s, end);
            if (!bad.empty()) {
                Validation r = make(T, Verification::Corrupted, end, 10, "PNG image data: " + bad);
                r.fragmented = true;
                return r;
            }
            return make(T, Verification::StructureValid, end, 98, "all image data decoded");
        }
        pos = end;
    }
    return truncated(T, pos, "too many chunks");
}

// ---------------------------------------------------------------- GIF
Validation v_gif(BufferedSource& s, uint64_t max) {
    const FileType T = FileType::GIF;
    const uint8_t* p = s.peek(0, 13);
    if (!p || !(std::memcmp(p, "GIF87a", 6) == 0 || std::memcmp(p, "GIF89a", 6) == 0)) return mismatch(T, "no GIF header");
    uint64_t pos = 13;
    if (p[10] & 0x80) pos += 3ull * (1ull << ((p[10] & 7) + 1));
    int images = 0;
    auto skip_sub = [&](uint64_t& q) -> bool {
        for (int g = 0; g < 10000000; ++g) {
            const uint8_t* b = s.peek(q, 1);
            if (!b) return false;
            uint8_t n = b[0];
            ++q;
            if (n == 0) return true;
            q += n;
            if (q > max) return false;
        }
        return false;
    };
    for (int guard = 0; guard < 1000000 && pos < max; ++guard) {
        const uint8_t* b = s.peek(pos, 1);
        if (!b) return truncated(T, pos, "read error");
        if (b[0] == 0x3B) {
            if (!images) return make(T, Verification::HeaderValid, pos + 1, 60, "GIF without image frames");
            std::string bad = img::gif_check(s, pos + 1);
            if (!bad.empty()) {
                Validation r = make(T, Verification::Corrupted, pos + 1, 10, "GIF image data: " + bad);
                r.fragmented = true;
                return r;
            }
            return make(T, Verification::StructureValid, pos + 1, 95, "all frames decoded");
        }
        if (b[0] == 0x21) {
            pos += 2;
            if (!skip_sub(pos)) return truncated(T, std::min(pos, max), "extension block truncated");
        } else if (b[0] == 0x2C) {
            const uint8_t* d = s.peek(pos, 10);
            if (!d) return truncated(T, pos, "image descriptor truncated");
            pos += 10;
            if (d[9] & 0x80) pos += 3ull * (1ull << ((d[9] & 7) + 1));
            pos += 1;
            if (!skip_sub(pos)) return truncated(T, std::min(pos, max), "image data truncated");
            ++images;
        } else {
            return images ? truncated(T, pos, "block structure broken (fragmented or overwritten)", true)
                          : mismatch(T, "invalid GIF block");
        }
    }
    return truncated(T, std::min(pos, max), "GIF trailer not found");
}

// ---------------------------------------------------------------- BMP
Validation v_bmp(BufferedSource& s, uint64_t max) {
    const FileType T = FileType::BMP;
    const uint8_t* p = s.peek(0, 30);
    if (!p || p[0] != 'B' || p[1] != 'M') return mismatch(T, "no BMP header");
    uint32_t fsize = le32(p + 2), off = le32(p + 10), dib = le32(p + 14);
    static const uint32_t dibs[] = {12, 40, 52, 56, 64, 108, 124};
    if (std::find(std::begin(dibs), std::end(dibs), dib) == std::end(dibs)) return mismatch(T, "unknown DIB header size");
    int64_t w, h;
    uint16_t planes, bpp;
    uint32_t comp = 0;
    if (dib == 12) { w = le16(p + 18); h = int16_t(le16(p + 20)); planes = le16(p + 22); bpp = le16(p + 24); }
    else {
        const uint8_t* q = s.peek(0, 34);
        if (!q) return truncated(T, 0, "header truncated");
        w = int32_t(le32(q + 18)); h = int32_t(le32(q + 22)); planes = le16(q + 26); bpp = le16(q + 28); comp = le32(q + 30);
    }
    if (planes != 1 || w <= 0 || w > 65535 || h == 0 || h > 65535 || h < -65535) return mismatch(T, "implausible BMP dimensions");
    if (!(bpp == 1 || bpp == 4 || bpp == 8 || bpp == 16 || bpp == 24 || bpp == 32)) return mismatch(T, "invalid bit depth");
    if (off < 14 + dib || fsize < off) return mismatch(T, "pixel data offset inconsistent");
    if (fsize > max) return truncated(T, max, "declared size exceeds limit");
    if (comp == 0 || comp == 3) {
        uint64_t row = ((uint64_t(w) * bpp + 31) / 32) * 4;
        uint64_t img = row * uint64_t(h < 0 ? -h : h);
        if (uint64_t(off) + img > uint64_t(fsize) + 4)
            return make(T, Verification::HeaderValid, fsize, 50, "declared size smaller than pixel data");
    }
    Validation r = make(T, Verification::StructureValid, fsize, 80);
    return r;
}

// ---------------------------------------------------------------- TIFF
Validation v_tiff(BufferedSource& s, uint64_t max) {
    const FileType T = FileType::TIFF;
    const uint8_t* p = s.peek(0, 8);
    if (!p) return mismatch(T, "too short");
    bool le;
    if (std::memcmp(p, "II*\0", 4) == 0) le = true;
    else if (std::memcmp(p, "MM\0*", 4) == 0) le = false;
    else return mismatch(T, "no TIFF header");
    auto u16 = [&](const uint8_t* q) { return le ? le16(q) : be16(q); };
    auto u32 = [&](const uint8_t* q) { return le ? le32(q) : be32(q); };
    static const uint32_t tsz[19] = {0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8, 4, 0, 0, 8, 8, 8};
    uint64_t maxend = 8;
    std::vector<uint32_t> queue{u32(p + 4)};
    std::set<uint32_t> seen;
    int ifds = 0;
    auto read_array = [&](uint16_t type, uint32_t cnt, const uint8_t* entry, std::vector<uint64_t>& out) -> bool {
        uint32_t es = type == 3 ? 2 : type == 4 ? 4 : type == 16 ? 8 : 0;
        if (!es || cnt > 1000000) return false;
        uint64_t bytes = uint64_t(cnt) * es;
        const uint8_t* src = entry + 8;
        std::vector<uint8_t> buf;
        if (bytes > 4) {
            uint32_t at = u32(entry + 8);
            if (!range_within(at, bytes, max)) return false;
            buf.resize(size_t(bytes));
            if (!s.read(at, buf.data(), buf.size())) return false;
            src = buf.data();
        }
        for (uint32_t i = 0; i < cnt; ++i)
            out.push_back(es == 2 ? u16(src + 2 * i) : es == 4 ? u32(src + 4 * i) : (le ? le64(src + 8 * i) : be64(src + 8 * i)));
        return true;
    };
    while (!queue.empty() && ifds < 512) {
        uint32_t ifd = queue.back();
        queue.pop_back();
        if (ifd == 0 || !seen.insert(ifd).second) continue;
        ++ifds;
        const uint8_t* c = s.peek(ifd, 2);
        if (!c || ifd >= max) return ifds > 1 ? make(T, Verification::HeaderValid, maxend, 50, "IFD outside data") : mismatch(T, "first IFD outside data");
        uint16_t n = u16(c);
        if (n == 0 || n > 4096) return ifds > 1 ? make(T, Verification::HeaderValid, maxend, 50, "invalid IFD") : mismatch(T, "invalid IFD entry count");
        uint64_t ifd_end = uint64_t(ifd) + 2 + uint64_t(n) * 12 + 4;
        if (ifd_end > max) return truncated(T, max, "IFD beyond limit");
        maxend = std::max(maxend, ifd_end);
        std::vector<uint8_t> ents(size_t(n) * 12 + 4);
        if (!s.read(ifd + 2, ents.data(), ents.size())) return truncated(T, ifd, "IFD unreadable");
        std::vector<uint64_t> offs, cnts;
        for (uint16_t i = 0; i < n; ++i) {
            const uint8_t* e = ents.data() + 12 * i;
            uint16_t tag = u16(e), type = u16(e + 2);
            uint32_t cnt = u32(e + 4);
            if (type == 0 || type > 18) continue;
            uint64_t bytes = uint64_t(cnt) * tsz[type];
            if (bytes > 4) {
                uint64_t at = u32(e + 8);
                if (at + bytes <= max) maxend = std::max(maxend, at + bytes);
            }
            if (tag == 273 || tag == 324) read_array(type, cnt, e, offs);
            else if (tag == 279 || tag == 325) read_array(type, cnt, e, cnts);
            else if (tag == 330 || tag == 34665 || tag == 34853) {
                std::vector<uint64_t> sub;
                if (read_array(type == 13 ? 4 : type, cnt, e, sub))
                    for (auto v : sub) if (v && v < max) queue.push_back(uint32_t(v));
            }
        }
        for (size_t i = 0; i < offs.size() && i < cnts.size(); ++i)
            if (offs[i] + cnts[i] <= max) maxend = std::max(maxend, offs[i] + cnts[i]);
            else return truncated(T, max, "image strip beyond size limit");
        uint32_t next = u32(ents.data() + size_t(n) * 12);
        if (next) queue.push_back(next);
    }
    return make(T, Verification::StructureValid, maxend, 80);
}

// Walks a classic "xref" table and checks that every in-use entry points to
// "<num> <gen> obj". Returns the number of bad entries.
int check_pdf_xref(BufferedSource& s, uint64_t at, uint64_t end, int& checked, std::string& why) {
    uint64_t pos = at + 4;
    int bad = 0;
    auto skip_ws = [&]() { for (;;) { const uint8_t* c = s.peek(pos, 1); if (!c || !std::isspace(*c)) return; ++pos; } };
    auto read_num = [&](uint64_t& v) -> bool {
        skip_ws();
        v = 0;
        int digits = 0;
        for (;;) { const uint8_t* c = s.peek(pos, 1); if (!c || !std::isdigit(*c) || digits > 12) break; v = v * 10 + uint64_t(*c - '0'); ++pos; ++digits; }
        return digits > 0;
    };
    for (int sections = 0; sections < 10000 && checked < 50000; ++sections) {
        skip_ws();
        const uint8_t* c = s.peek(pos, 7);
        if (!c || std::memcmp(c, "trailer", 7) == 0) break;
        uint64_t first, count;
        if (!read_num(first) || !read_num(count)) { why = "malformed xref subsection"; return bad + 1; }
        skip_ws();
        for (uint64_t k = 0; k < count && checked < 50000; ++k) {
            const uint8_t* e = s.peek(pos, 18);
            if (!e) { why = "xref table truncated"; return bad + 1; }
            uint64_t off = 0;
            for (int d = 0; d < 10; ++d) off = off * 10 + uint64_t(e[d] - '0');
            char kind = char(e[17]);
            pos += 18;
            skip_ws();
            if (kind != 'n' || off == 0) continue;
            ++checked;
            uint64_t obj = first + k;
            bool ok = false;
            if (off < end) {
                const uint8_t* o = s.peek(off, size_t(std::min<uint64_t>(40, end - off)));
                if (o) {
                    std::string h(reinterpret_cast<const char*>(o), size_t(std::min<uint64_t>(40, end - off)));
                    std::string want = std::to_string(obj) + " ";
                    ok = h.rfind(want, 0) == 0 && h.find("obj") != std::string::npos;
                }
            }
            if (!ok) { ++bad; if (why.empty()) why = "object " + std::to_string(obj) + " not found"; }
        }
    }
    return bad;
}

bool has_root(BufferedSource& s, uint64_t from, uint64_t end) {
    const char root[] = "/Root";
    return s.find(from, end, root, 5) != UINT64_MAX;
}

// ---------------------------------------------------------------- PDF
Validation v_pdf(BufferedSource& s, uint64_t max) {
    const FileType T = FileType::PDF;
    const uint8_t* p = s.peek(0, 8);
    if (!p || std::memcmp(p, "%PDF-", 5) != 0 || !std::isdigit(p[5])) return mismatch(T, "no %PDF header");
    uint64_t pos = 5, end = 0;
    for (int guard = 0; guard < 100000; ++guard) {
        uint64_t q = s.find(pos, max, "%%EOF", 5);
        if (q == UINT64_MAX) break;
        uint64_t e = q + 5;
        const uint8_t* t = s.peek(e, 2);
        if (t && t[0] == '\r' && t[1] == '\n') e += 2;
        else if (t && (t[0] == '\n' || t[0] == '\r')) e += 1;
        end = e;
        // Incremental updates continue with "N 0 obj" or "xref"; anything
        // else means the file ended here.
        const uint8_t* nx = s.peek(e, std::min<uint64_t>(16, s.size() - std::min(e, s.size())));
        uint64_t k = 0;
        bool more = false;
        if (nx) {
            size_t avail = size_t(std::min<uint64_t>(16, s.size() - e));
            while (k < avail && std::isspace(nx[k])) ++k;
            if (k < avail && (std::isdigit(nx[k]) || nx[k] == 'x' || (nx[k] == '%' && !(k + 4 < avail && nx[k + 1] == 'P'))))
                more = true;
        }
        if (!more) break;
        pos = e;
    }
    if (!end) return truncated(T, std::min<uint64_t>(max, 10u << 20), "%%EOF not found within size limit");
    // startxref sanity check.
    uint64_t from = end > 1100 ? end - 1100 : 0;
    uint64_t sx = UINT64_MAX, f = from;
    for (;;) { uint64_t q = s.find(f, end, "startxref", 9); if (q == UINT64_MAX) break; sx = q; f = q + 1; }
    if (sx != UINT64_MAX) {
        size_t avail = size_t(std::min<uint64_t>(24, end - std::min(end, sx + 9)));
        const uint8_t* d = avail ? s.peek(sx + 9, avail) : nullptr;
        if (d) {
            size_t i = 0;
            while (i < avail && std::isspace(d[i])) ++i;
            uint64_t v = 0;
            size_t st = i;
            while (i < avail && std::isdigit(d[i]) && v < (uint64_t(1) << 50)) v = v * 10 + (d[i++] - '0');
            if (i > st && v < end) {
                const uint8_t* x = s.peek(v, 4);
                if (x && std::memcmp(x, "xref", 4) == 0) {
                    std::string why;
                    int checked = 0, bad = check_pdf_xref(s, v, end, checked, why);
                    if (bad > 0) {
                        Validation r = make(T, Verification::Corrupted, end, 15,
                                            std::to_string(bad) + " of " + std::to_string(checked) + " objects missing at their recorded offsets (" + why + ")");
                        r.fragmented = true;
                        return r;
                    }
                    if (!has_root(s, v, end)) return make(T, Verification::HeaderValid, end, 60, "trailer has no /Root");
                    return make(T, Verification::StructureValid, end, 95, std::to_string(checked) + " objects verified via cross-reference table");
                }
                if (x && std::isdigit(x[0])) {
                    // Cross-reference stream (PDF 1.5+): the pointer must reach an XRef object.
                    const uint8_t* o = s.peek(v, size_t(std::min<uint64_t>(1024, end - v)));
                    std::string head(reinterpret_cast<const char*>(o), o ? size_t(std::min<uint64_t>(1024, end - v)) : 0);
                    if (head.find(" obj") != std::string::npos && head.find("/XRef") != std::string::npos)
                        return make(T, Verification::StructureValid, end, 90, "cross-reference stream located");
                    return make(T, Verification::Corrupted, end, 15, "startxref does not point to a cross-reference object");
                }
            }
        }
    }
    return make(T, Verification::HeaderValid, end, 65, "cross-reference pointer not verified");
}

// ---------------------------------------------------------------- OLE (DOC/XLS/PPT)
Validation v_ole(BufferedSource& s, uint64_t max) {
    static const uint8_t sig[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
    const uint8_t* h = s.peek(0, 512);
    if (!h || std::memcmp(h, sig, 8) != 0) return mismatch(FileType::OLE, "no OLE compound file signature");
    uint16_t major = le16(h + 26), order = le16(h + 28), shift = le16(h + 30), mshift = le16(h + 32);
    if (order != 0xFFFE || mshift != 6 || !((major == 3 && shift == 9) || (major == 4 && shift == 12)))
        return mismatch(FileType::OLE, "invalid compound file header");
    uint32_t ss = 1u << shift;
    uint32_t nfat = le32(h + 44), first_dir = le32(h + 48), first_difat = le32(h + 68), ndifat = le32(h + 72);
    if (nfat == 0 || nfat > 65536) return mismatch(FileType::OLE, "invalid FAT sector count");
    std::vector<uint8_t> hdr(h, h + 512);
    std::vector<uint32_t> fat_secs;
    for (int i = 0; i < 109 && fat_secs.size() < nfat; ++i) {
        uint32_t v = le32(hdr.data() + 76 + 4 * i);
        if (v == 0xFFFFFFFFu) break;
        fat_secs.push_back(v);
    }
    uint32_t d = first_difat;
    std::vector<uint8_t> sec(ss);
    for (uint32_t k = 0; k < ndifat && d < 0xFFFFFFFAu && fat_secs.size() < nfat; ++k) {
        if (!s.read(uint64_t(d + 1) * ss, sec.data(), ss)) return truncated(FileType::OLE, 0, "DIFAT unreadable");
        for (uint32_t i = 0; i + 1 < ss / 4 && fat_secs.size() < nfat; ++i) fat_secs.push_back(le32(sec.data() + 4 * i));
        d = le32(sec.data() + ss - 4);
    }
    std::vector<uint32_t> fat;
    fat.reserve(size_t(fat_secs.size()) * (ss / 4));
    for (uint32_t fs : fat_secs) {
        uint64_t off = uint64_t(fs + 1ull) * ss;
        if (fs >= 0xFFFFFFFAu || off + ss > max || !s.read(off, sec.data(), ss))
            return truncated(FileType::OLE, std::min<uint64_t>(off, max), "FAT sector unreadable (fragmented or truncated)", true);
        for (uint32_t i = 0; i < ss / 4; ++i) fat.push_back(le32(sec.data() + 4 * i));
    }
    int64_t hi = -1;
    for (size_t i = 0; i < fat.size(); ++i) if (fat[i] != 0xFFFFFFFFu) hi = int64_t(i);
    if (hi < 0) return mismatch(FileType::OLE, "empty FAT");
    uint64_t len = uint64_t(hi + 2) * ss;
    if (len > max) return truncated(FileType::OLE, max, "compound file larger than limit");
    // Walk the directory chain to identify the application.
    FileType t = FileType::OLE;
    bool root = false;
    uint32_t ds = first_dir;
    std::set<uint32_t> seen;
    for (int n = 0; n < 256 && ds < fat.size() && seen.insert(ds).second; ++n) {
        if (!s.read(uint64_t(ds + 1ull) * ss, sec.data(), ss)) break;
        for (uint32_t e = 0; e + 128 <= ss; e += 128) {
            uint16_t nl = le16(sec.data() + e + 64);
            if (nl < 2 || nl > 64) continue;
            std::string name = utf16le_to_utf8(sec.data() + e, nl / 2 - 1);
            if (sec[e + 66] == 5) root = true;
            if (name == "WordDocument") t = FileType::DOC;
            else if ((name == "Workbook" || name == "Book") && t == FileType::OLE) t = FileType::XLS;
            else if (name == "PowerPoint Document" && t == FileType::OLE) t = FileType::PPT;
        }
        ds = fat[ds];
    }
    if (!root) return truncated(t, len, "directory root entry not found (fragmented?)", true);
    return make(t, Verification::StructureValid, len, 90);
}

// Light XML well-formedness check: balanced start/end tags, no stray '<'.
bool xml_balanced(const std::vector<uint8_t>& x) {
    std::vector<std::string> stack;
    size_t i = 0, n = x.size();
    if (n >= 3 && x[0] == 0xEF && x[1] == 0xBB && x[2] == 0xBF) i = 3;
    bool root = false;
    while (i < n) {
        if (x[i] != '<') { ++i; continue; }
        auto starts = [&](const char* t) { size_t l = std::strlen(t); return i + l <= n && std::memcmp(&x[i], t, l) == 0; };
        auto skip_to = [&](const char* t) {
            size_t l = std::strlen(t);
            for (size_t j = i; j + l <= n; ++j) if (std::memcmp(&x[j], t, l) == 0) { i = j + l; return true; }
            return false;
        };
        if (starts("<?")) { if (!skip_to("?>")) return false; continue; }
        if (starts("<!--")) { if (!skip_to("-->")) return false; continue; }
        if (starts("<![CDATA[")) { if (!skip_to("]]>")) return false; continue; }
        if (starts("<!")) { if (!skip_to(">")) return false; continue; }
        size_t j = i + 1;
        bool closing = j < n && x[j] == '/';
        if (closing) ++j;
        size_t name_start = j;
        while (j < n && x[j] != '>' && x[j] != '/' && x[j] != ' ' && x[j] != '\t' && x[j] != '\r' && x[j] != '\n') ++j;
        std::string name(reinterpret_cast<const char*>(&x[name_start]), j - name_start);
        if (name.empty()) return false;
        char quote = 0;
        while (j < n && (quote || x[j] != '>')) {
            if (!quote && (x[j] == '"' || x[j] == '\'')) quote = char(x[j]);
            else if (quote && x[j] == uint8_t(quote)) quote = 0;
            ++j;
        }
        if (j >= n) return false;
        bool self_close = x[j - 1] == '/';
        if (closing) {
            if (stack.empty() || stack.back() != name) return false;
            stack.pop_back();
        } else if (!self_close) {
            stack.push_back(name);
            root = true;
        } else {
            root = true;
        }
        if (stack.size() > 4096) return false;
        i = j + 1;
    }
    return root && stack.empty();
}

struct ZipCheck {
    bool corrupted = false;
    bool unverifiable = false; // encrypted / unsupported compression in some entries
    std::string note;
    uint32_t entries = 0, verified = 0;
};

// Decompresses every entry listed in the central directory and verifies its
// CRC-32 and size. For OOXML documents the required parts must exist and the
// main XML parts must be complete.
ZipCheck check_zip_contents(BufferedSource& s, uint64_t cd_start, uint64_t cd_end, FileType t) {
    ZipCheck r;
    const uint64_t kMaxEntry = 256ull << 20, kMaxTotal = 1ull << 30;
    uint64_t total = 0;
    std::vector<uint8_t> comp, out;
    std::set<std::string> names;
    std::string main_part = t == FileType::DOCX ? "word/document.xml" : t == FileType::XLSX ? "xl/workbook.xml"
                          : t == FileType::PPTX ? "ppt/presentation.xml" : "";
    for (uint64_t pos = cd_start; pos + 46 <= cd_end && r.entries < 100000;) {
        const uint8_t* c = s.peek(pos, 46);
        if (!c || le32(c) != 0x02014b50) break;
        uint16_t flags = le16(c + 8), method = le16(c + 10), nlen = le16(c + 28), xlen = le16(c + 30), klen = le16(c + 32);
        uint32_t crc = le32(c + 16);
        uint64_t csize = le32(c + 20), usize = le32(c + 24), loff = le32(c + 42);
        const uint8_t* nm = s.peek(pos + 46, nlen);
        std::string name = nm ? std::string(reinterpret_cast<const char*>(nm), nlen) : std::string();
        if (xlen && (csize == 0xFFFFFFFFu || usize == 0xFFFFFFFFu || loff == 0xFFFFFFFFu)) {
            const uint8_t* x = s.peek(pos + 46 + nlen, xlen);
            for (uint32_t o = 0; x && o + 4 <= xlen;) {
                uint16_t id = le16(x + o), sz = le16(x + o + 2);
                if (id == 0x0001) {
                    uint32_t q = o + 4;
                    if (usize == 0xFFFFFFFFu && q + 8 <= o + 4u + sz) { usize = le64(x + q); q += 8; }
                    if (csize == 0xFFFFFFFFu && q + 8 <= o + 4u + sz) { csize = le64(x + q); q += 8; }
                    if (loff == 0xFFFFFFFFu && q + 8 <= o + 4u + sz) { loff = le64(x + q); }
                    break;
                }
                o += 4u + sz;
            }
        }
        pos += 46ull + nlen + xlen + klen;
        ++r.entries;
        names.insert(name);
        if (!name.empty() && name.back() == '/') { ++r.verified; continue; } // directory entry
        if (flags & 1) { r.unverifiable = true; continue; }                   // encrypted
        if (method != 0 && method != 8) { r.unverifiable = true; continue; }  // e.g. deflate64 / bzip2
        if (csize > kMaxEntry || usize > kMaxEntry || total + usize > kMaxTotal) { r.unverifiable = true; continue; }
        const uint8_t* l = s.peek(loff, 30);
        if (!l || le32(l) != 0x04034b50) { r.corrupted = true; r.note = "local header missing for '" + name + "'"; break; }
        uint64_t data = loff + 30 + le16(l + 26) + le16(l + 28);
        comp.resize(size_t(csize));
        if (csize && !s.read(data, comp.data(), comp.size())) { r.corrupted = true; r.note = "data unreadable for '" + name + "'"; break; }
        if (method == 0) {
            out = comp;
        } else {
            InflateStatus st = inflate_raw(comp.data(), comp.size(), out, size_t(usize) + 1);
            if (st != InflateStatus::Ok) {
                r.corrupted = true;
                r.note = std::string("'") + name + "': " + inflate_status_name(st);
                break;
            }
        }
        total += out.size();
        if (out.size() != usize || crc32(out.data(), out.size()) != crc) {
            r.corrupted = true;
            r.note = "CRC/size mismatch in '" + name + "' (content damaged or overwritten)";
            break;
        }
        if ((name == main_part || name == "[Content_Types].xml") && !xml_balanced(out)) {
            r.corrupted = true;
            r.note = "'" + name + "' is not complete XML";
            break;
        }
        ++r.verified;
    }
    if (!r.corrupted && !main_part.empty()) {
        for (const char* req : {"[Content_Types].xml", "_rels/.rels"})
            if (!names.count(req)) { r.corrupted = true; r.note = std::string("required part '") + req + "' missing"; }
        if (!r.corrupted && !names.count(main_part)) { r.corrupted = true; r.note = "required part '" + main_part + "' missing"; }
    }
    return r;
}

// ---------------------------------------------------------------- ZIP / OOXML
Validation v_zip(BufferedSource& s, uint64_t max) {
    const uint8_t* p = s.peek(0, 4);
    if (!p || le32(p) != 0x04034b50) return mismatch(FileType::ZIP, "no ZIP local header");
    uint64_t pos = 0, cd_start = UINT64_MAX;
    uint32_t entries = 0, cd_count = 0;
    bool word = false, xl = false, ppt = false, ctypes = false;
    auto note_name = [&](const uint8_t* n, size_t len) {
        std::string nm(reinterpret_cast<const char*>(n), len);
        if (nm.rfind("word/", 0) == 0) word = true;
        else if (nm.rfind("xl/", 0) == 0) xl = true;
        else if (nm.rfind("ppt/", 0) == 0) ppt = true;
        else if (nm == "[Content_Types].xml") ctypes = true;
    };
    auto type = [&]() {
        if (ctypes || word || xl || ppt) {
            if (word) return FileType::DOCX;
            if (xl) return FileType::XLSX;
            if (ppt) return FileType::PPTX;
        }
        return FileType::ZIP;
    };
    for (int guard = 0; guard < 2000000; ++guard) {
        const uint8_t* h = s.peek(pos, 4);
        if (!h) return truncated(type(), pos, "archive ends before end-of-central-directory");
        uint32_t sig = le32(h);
        if (sig == 0x04034b50) {
            if (cd_start != UINT64_MAX) return truncated(type(), pos, "local header after central directory", true);
            const uint8_t* l = s.peek(pos, 30);
            if (!l) return truncated(type(), pos, "local header truncated");
            uint16_t flags = le16(l + 6), nlen = le16(l + 26), xlen = le16(l + 28);
            uint64_t csize = le32(l + 18);
            const uint8_t* nm = s.peek(pos + 30, nlen);
            if (nm) note_name(nm, nlen);
            if (csize == 0xFFFFFFFFu && xlen) {
                const uint8_t* x = s.peek(pos + 30 + nlen, xlen);
                for (uint32_t o = 0; x && o + 4 <= xlen;) {
                    uint16_t id = le16(x + o), sz = le16(x + o + 2);
                    if (id == 0x0001 && sz >= 16 && o + 4 + 16 <= xlen) { csize = le64(x + o + 4 + 8); break; }
                    o += 4u + sz;
                }
            }
            uint64_t data = pos + 30 + nlen + xlen;
            if (flags & 0x08) {
                // Sizes are in a trailing data descriptor: look for a signed
                // descriptor whose compressed-size field matches its position.
                uint64_t f = data;
                bool found = false;
                for (int k = 0; k < 4096 && !found; ++k) {
                    uint64_t q = s.find(f, max, "PK\x07\x08", 4);
                    if (q == UINT64_MAX) break;
                    const uint8_t* dd = s.peek(q, 24);
                    if (dd && le32(dd + 8) == q - data) { pos = q + 16; found = true; }
                    else if (dd && le64(dd + 8) == q - data) { pos = q + 24; found = true; }
                    f = q + 1;
                }
                if (!found) return truncated(type(), data, "data descriptor not found (fragmented?)", true);
            } else {
                pos = data + csize;
            }
            if (pos > max) return truncated(type(), max, "entry extends beyond size limit");
            ++entries;
        } else if (sig == 0x02014b50) {
            if (cd_start == UINT64_MAX) cd_start = pos;
            const uint8_t* c = s.peek(pos, 46);
            if (!c) return truncated(type(), pos, "central directory truncated");
            uint16_t n = le16(c + 28), x = le16(c + 30), k = le16(c + 32);
            const uint8_t* nm = s.peek(pos + 46, n);
            if (nm) note_name(nm, n);
            pos += 46ull + n + x + k;
            ++cd_count;
        } else if (sig == 0x06064b50) {
            const uint8_t* z = s.peek(pos, 12);
            if (!z) return truncated(type(), pos, "zip64 record truncated");
            pos += 12 + le64(z + 4);
        } else if (sig == 0x07064b50) {
            pos += 20;
        } else if (sig == 0x05054b50) {
            const uint8_t* z = s.peek(pos, 6);
            if (!z) return truncated(type(), pos, "signature record truncated");
            pos += 6 + le16(z + 4);
        } else if (sig == 0x06054b50) {
            const uint8_t* e = s.peek(pos, 22);
            if (!e) return truncated(type(), pos, "EOCD truncated");
            uint16_t total = le16(e + 10), clen = le16(e + 20);
            uint32_t cdoff = le32(e + 16);
            uint64_t len = pos + 22 + clen;
            if (len > max) return truncated(type(), max, "comment beyond limit");
            bool consistent = (cdoff == 0xFFFFFFFFu || cdoff == cd_start || (cd_start == UINT64_MAX && cd_count == 0)) &&
                              (total == 0xFFFF || total == cd_count) && cd_count >= entries;
            if (consistent) {
                uint64_t cd_end = std::min<uint64_t>(pos, max);
                ZipCheck zc = check_zip_contents(s, cd_start == UINT64_MAX ? pos : cd_start, cd_end, type());
                if (zc.corrupted) {
                    Validation r = make(type(), Verification::Corrupted, len, 15, zc.note);
                    r.fragmented = true;
                    return r;
                }
                if (zc.unverifiable)
                    return make(type(), Verification::HeaderValid, len, 70, "some entries are encrypted or use unsupported compression; their content was not verified");
                return make(type(), Verification::StructureValid, len, 97,
                            std::to_string(zc.verified) + " entries decompressed, CRC-32 verified");
            }
            return make(type(), Verification::HeaderValid, len, 55, "central directory does not match local entries");
        } else {
            return entries ? truncated(type(), pos, "record structure broken (fragmented or overwritten)", true)
                           : mismatch(FileType::ZIP, "broken ZIP structure");
        }
        if (pos > max) return truncated(type(), max, "beyond size limit");
    }
    return truncated(type(), pos, "too many entries");
}

// ---------------------------------------------------------------- RAR
bool read_vint(BufferedSource& s, uint64_t pos, uint64_t& v, uint32_t& n) {
    v = 0; n = 0;
    for (int i = 0; i < 10; ++i) {
        const uint8_t* b = s.peek(pos + i, 1);
        if (!b) return false;
        v |= uint64_t(b[0] & 0x7F) << (7 * i);
        ++n;
        if (!(b[0] & 0x80)) return true;
    }
    return false;
}

Validation v_rar(BufferedSource& s, uint64_t max) {
    const FileType T = FileType::RAR;
    const uint8_t* p = s.peek(0, 8);
    if (!p || std::memcmp(p, "Rar!\x1A\x07", 6) != 0) return mismatch(T, "no RAR signature");
    if (p[6] == 0x00) {
        uint64_t pos = 7;
        int files = 0;
        for (int guard = 0; guard < 1000000; ++guard) {
            const uint8_t* h = s.peek(pos, 7);
            if (!h) return files ? make(T, Verification::HeaderValid, pos, 55, "no end-of-archive block") : truncated(T, pos, "header truncated");
            uint16_t crc = le16(h), flags = le16(h + 3), hs = le16(h + 5);
            uint8_t type = h[2];
            if (hs < 7 || type < 0x72 || type > 0x7B)
                return files ? truncated(T, pos, "block structure broken (fragmented?)", true) : mismatch(T, "invalid RAR block");
            const uint8_t* hb = s.peek(pos, hs);
            if (!hb) return truncated(T, pos, "header truncated");
            if ((type == 0x73 || type == 0x74) && (crc32(hb + 2, hs - 2) & 0xFFFF) != crc)
                return files ? truncated(T, pos, "header CRC mismatch (fragmented or overwritten)", true) : mismatch(T, "main header CRC mismatch");
            uint64_t add = 0;
            if ((flags & 0x8000) || type == 0x74) {
                if (hs < 11) return truncated(T, pos, "header too small", true);
                add = le32(hb + 7);
                if (type == 0x74 && (flags & 0x100) && hs >= 36) add |= uint64_t(le32(hb + 32)) << 32;
            }
            if (type == 0x74) ++files;
            pos += hs + add;
            if (type == 0x7B) return make(T, Verification::StructureValid, pos, 92);
            if (pos > max) return truncated(T, max, "archive beyond size limit");
        }
        return truncated(T, pos, "too many blocks");
    }
    if (p[6] == 0x01 && p[7] == 0x00) {
        uint64_t pos = 8;
        int blocks = 0;
        for (int guard = 0; guard < 1000000; ++guard) {
            const uint8_t* c = s.peek(pos, 4);
            if (!c) return truncated(T, pos, "header truncated");
            uint64_t hsize; uint32_t vl;
            if (!read_vint(s, pos + 4, hsize, vl) || hsize == 0 || hsize > (2u << 20))
                return blocks ? truncated(T, pos, "header broken (fragmented?)", true) : mismatch(T, "invalid RAR5 header");
            uint64_t hstart = pos + 4 + vl;
            std::vector<uint8_t> hb(size_t(vl + hsize));
            if (!s.read(pos + 4, hb.data(), hb.size())) return truncated(T, pos, "header unreadable");
            if (crc32(hb.data(), hb.size()) != le32(c))
                return blocks ? truncated(T, pos, "header CRC mismatch (fragmented or overwritten)", true) : mismatch(T, "RAR5 header CRC mismatch");
            uint64_t q = hstart, type, flags, extra = 0, dsize = 0; uint32_t n;
            if (!read_vint(s, q, type, n)) return truncated(T, pos, "bad header");
            q += n;
            if (!read_vint(s, q, flags, n)) return truncated(T, pos, "bad header");
            q += n;
            if (flags & 1) { if (!read_vint(s, q, extra, n)) return truncated(T, pos, "bad header"); q += n; }
            if (flags & 2) { if (!read_vint(s, q, dsize, n)) return truncated(T, pos, "bad header"); q += n; }
            if (type < 1 || type > 5) return truncated(T, pos, "unknown block type", true);
            ++blocks;
            pos = hstart + hsize + dsize;
            if (type == 5) return make(T, Verification::StructureValid, pos, 95);
            if (pos > max) return truncated(T, max, "archive beyond size limit");
        }
        return truncated(T, pos, "too many blocks");
    }
    return mismatch(T, "unknown RAR version");
}

// ---------------------------------------------------------------- 7z
Validation v_7z(BufferedSource& s, uint64_t max) {
    const FileType T = FileType::SEVENZ;
    static const uint8_t sig[6] = {'7', 'z', 0xBC, 0xAF, 0x27, 0x1C};
    const uint8_t* p = s.peek(0, 32);
    if (!p || std::memcmp(p, sig, 6) != 0) return mismatch(T, "no 7z signature");
    if (crc32(p + 12, 20) != le32(p + 8)) return mismatch(T, "start header CRC mismatch");
    uint64_t off = le64(p + 12), size = le64(p + 20);
    uint32_t ncrc = le32(p + 28);
    uint64_t end;
    if (add_overflows<uint64_t>(32, off, &end) || add_overflows(end, size, &end)) return mismatch(T, "header offsets overflow");
    if (end > max) return truncated(T, max, "archive larger than limit");
    if (size == 0) return make(T, Verification::StructureValid, end, 90);
    if (size <= (16u << 20)) {
        std::vector<uint8_t> nh(static_cast<size_t>(size));
        if (!s.read(32 + off, nh.data(), nh.size())) return truncated(T, end, "next header unreadable");
        if (crc32(nh.data(), nh.size()) != ncrc) return truncated(T, end, "next header CRC mismatch (fragmented or overwritten)", true);
        return make(T, Verification::StructureValid, end, 97);
    }
    return make(T, Verification::HeaderValid, end, 75, "next header too large to verify");
}

// ---------------------------------------------------------------- ISO BMFF (MP4/MOV)
bool printable4(const uint8_t* t) {
    for (int i = 0; i < 4; ++i) if (!(t[i] >= 0x20 && t[i] <= 0x7E) && t[i] != 0xA9) return false;
    return true;
}
bool known_top_box(const uint8_t* t) {
    static const char* k[] = {"ftyp", "moov", "mdat", "free", "skip", "wide", "uuid", "meta", "pdin", "moof",
                              "mfra", "styp", "sidx", "ssix", "prft", "emsg", "pnot", "junk", "udta", "PICT", "beam"};
    for (auto* x : k) if (std::memcmp(t, x, 4) == 0) return true;
    return false;
}

Validation v_bmff(BufferedSource& s, uint64_t max) {
    const uint8_t* p = s.peek(0, 12);
    if (!p || !printable4(p + 4) || !known_top_box(p + 4)) return mismatch(FileType::MP4, "no ISO media box");
    bool ftyp = false, moov = false, mdat = false;
    FileType t = FileType::MOV;
    uint64_t pos = 0;
    int boxes = 0;
    for (int guard = 0; guard < 1000000; ++guard) {
        const uint8_t* h = s.peek(pos, 8);
        if (!h) break;
        uint64_t size = be32(h);
        if (!printable4(h + 4) || !known_top_box(h + 4)) break; // end of file
        if (size == 1) {
            const uint8_t* l = s.peek(pos + 8, 8);
            if (!l) return truncated(t, pos, "box header truncated");
            size = be64(l);
            if (size < 16) return truncated(t, pos, "invalid large box size", true);
        } else if (size == 0) {
            return truncated(t, max, "box extends to end of stream (size unknown)");
        } else if (size < 8) {
            break;
        }
        if (std::memcmp(h + 4, "ftyp", 4) == 0) {
            if (pos != 0) break; // a second ftyp starts the next file
            ftyp = true;
            const uint8_t* b = s.peek(pos + 8, 4);
            if (b) t = std::memcmp(b, "qt  ", 4) == 0 ? FileType::MOV : FileType::MP4;
        }
        if (std::memcmp(h + 4, "moov", 4) == 0) moov = true;
        if (std::memcmp(h + 4, "mdat", 4) == 0) mdat = true;
        ++boxes;
        uint64_t next;
        if (add_overflows(pos, size, &next) || next > max) return truncated(t, max, "box extends beyond size limit");
        pos = next;
        if (pos == s.size()) break;
    }
    if (boxes == 0) return mismatch(t, "no boxes");
    if (moov && mdat) return make(t, Verification::StructureValid, pos, ftyp ? 90 : 75);
    if (mdat && !moov) {
        Validation r = truncated(t, pos, "'moov' index missing: video data present but not playable without repair", true);
        return r;
    }
    return make(t, Verification::HeaderValid, pos, 45, "media data box not found");
}

// ---------------------------------------------------------------- RIFF (AVI/WAV)
Validation v_riff(BufferedSource& s, uint64_t max) {
    const uint8_t* p = s.peek(0, 12);
    if (!p || std::memcmp(p, "RIFF", 4) != 0) return mismatch(FileType::WAV, "no RIFF header");
    FileType t;
    if (std::memcmp(p + 8, "WAVE", 4) == 0) t = FileType::WAV;
    else if (std::memcmp(p + 8, "AVI ", 4) == 0) t = FileType::AVI;
    else return mismatch(FileType::WAV, "unsupported RIFF form");
    uint64_t total = 0;
    uint64_t riff_start = 0;
    bool fmt = false, data = false, hdrl = false, movi = false;
    for (int part = 0; part < 1024; ++part) {
        const uint8_t* r = s.peek(riff_start, 12);
        if (!r || std::memcmp(r, "RIFF", 4) != 0) break;
        if (part > 0 && std::memcmp(r + 8, "AVIX", 4) != 0) break;
        uint64_t rsize = le32(r + 4);
        if (rsize < 4) return mismatch(t, "RIFF size too small");
        uint64_t rend = riff_start + 8 + rsize + (rsize & 1);
        if (rend > max) return truncated(t, max, "RIFF larger than limit");
        uint64_t pos = riff_start + 12;
        while (pos + 8 <= rend) {
            const uint8_t* c = s.peek(pos, 12);
            if (!c) return truncated(t, pos, "chunk unreadable");
            if (!printable4(c)) return truncated(t, pos, "chunk structure broken (fragmented or overwritten)", true);
            uint64_t cs = le32(c + 4);
            if (std::memcmp(c, "fmt ", 4) == 0 && cs >= 16) {
                const uint8_t* f = s.peek(pos + 8, 16);
                if (f && le16(f + 2) >= 1 && le16(f + 2) <= 64 && le32(f + 4) > 0) fmt = true;
            }
            if (std::memcmp(c, "data", 4) == 0) data = true;
            if (std::memcmp(c, "LIST", 4) == 0 && cs >= 4) {
                if (std::memcmp(c + 8, "hdrl", 4) == 0) hdrl = true;
                if (std::memcmp(c + 8, "movi", 4) == 0) movi = true;
            }
            pos += 8 + cs + (cs & 1);
        }
        total = rend;
        riff_start = rend;
        if (t == FileType::WAV) break;
    }
    if (t == FileType::WAV) {
        if (fmt && data) return make(t, Verification::StructureValid, total, 88);
        return make(t, Verification::HeaderValid, total, 45, "fmt/data chunk missing");
    }
    if (hdrl && movi) return make(t, Verification::StructureValid, total, 88);
    return make(t, Verification::HeaderValid, total, 45, "AVI header or movie list missing");
}

// ---------------------------------------------------------------- Matroska
bool ebml_id(BufferedSource& s, uint64_t pos, uint32_t& id, uint32_t& n) {
    const uint8_t* b = s.peek(pos, 1);
    if (!b || b[0] == 0) return false;
    n = 1;
    while (n <= 4 && !(b[0] & (0x80 >> (n - 1)))) ++n;
    if (n > 4) return false;
    const uint8_t* q = s.peek(pos, n);
    if (!q) return false;
    id = 0;
    for (uint32_t i = 0; i < n; ++i) id = (id << 8) | q[i];
    return true;
}
bool ebml_size(BufferedSource& s, uint64_t pos, uint64_t& v, uint32_t& n, bool& unknown) {
    const uint8_t* b = s.peek(pos, 1);
    if (!b || b[0] == 0) return false;
    n = 1;
    while (n <= 8 && !(b[0] & (0x80 >> (n - 1)))) ++n;
    if (n > 8) return false;
    const uint8_t* q = s.peek(pos, n);
    if (!q) return false;
    v = q[0] & (0xFF >> n);
    bool all = v == (0xFFu >> n);
    for (uint32_t i = 1; i < n; ++i) { v = (v << 8) | q[i]; all = all && q[i] == 0xFF; }
    unknown = all;
    return true;
}

Validation v_mkv(BufferedSource& s, uint64_t max) {
    const FileType T = FileType::MKV;
    uint32_t id, n; uint64_t sz; uint32_t sn; bool unk;
    if (!ebml_id(s, 0, id, n) || id != 0x1A45DFA3) return mismatch(T, "no EBML header");
    if (!ebml_size(s, n, sz, sn, unk) || unk || sz > 4096) return mismatch(T, "invalid EBML header size");
    uint64_t hdr_end = n + sn + sz;
    std::string doctype;
    for (uint64_t pos = n + sn; pos < hdr_end;) {
        uint32_t cid, cn; uint64_t csz; uint32_t csn; bool cu;
        if (!ebml_id(s, pos, cid, cn) || !ebml_size(s, pos + cn, csz, csn, cu) || cu) return mismatch(T, "EBML header corrupt");
        if (cid == 0x4282 && csz < 32) {
            const uint8_t* d = s.peek(pos + cn + csn, size_t(csz));
            if (d) doctype.assign(reinterpret_cast<const char*>(d), size_t(csz));
        }
        pos += cn + csn + csz;
    }
    if (doctype.rfind("matroska", 0) != 0 && doctype.rfind("webm", 0) != 0) return mismatch(T, "DocType is not matroska/webm");
    if (!ebml_id(s, hdr_end, id, n) || id != 0x18538067) return truncated(T, hdr_end, "Segment element missing", true);
    if (!ebml_size(s, hdr_end + n, sz, sn, unk)) return truncated(T, hdr_end, "Segment size invalid", true);
    uint64_t seg_data = hdr_end + n + sn;
    if (!unk) {
        uint64_t end = seg_data + sz;
        if (end > max) return truncated(T, max, "Segment larger than limit");
        uint32_t cid, cn;
        if (!ebml_id(s, seg_data, cid, cn)) return truncated(T, end, "Segment contents unreadable", true);
        return make(T, Verification::StructureValid, end, 85);
    }
    // Unknown-size segment (live recordings): walk known level-1 elements.
    static const uint32_t top[] = {0x114D9B74, 0x1549A966, 0x1654AE6B, 0x1F43B675, 0x1C53BB6B, 0x1043A770, 0x1254C367, 0x1941A469, 0xEC, 0xBF};
    uint64_t pos = seg_data;
    for (int g = 0; g < 1000000 && pos < max; ++g) {
        uint32_t cid, cn; uint64_t csz; uint32_t csn; bool cu;
        if (!ebml_id(s, pos, cid, cn) || std::find(std::begin(top), std::end(top), cid) == std::end(top)) break;
        if (!ebml_size(s, pos + cn, csz, csn, cu) || cu) return truncated(T, pos, "unknown-size cluster; end estimated");
        pos += cn + csn + csz;
    }
    Validation r = make(T, Verification::HeaderValid, std::min(pos, max), 60, "segment size unknown; end estimated from elements");
    r.size_estimated = true;
    return r;
}

// ---------------------------------------------------------------- MP3
Validation v_mp3(BufferedSource& s, uint64_t max) {
    const FileType T = FileType::MP3;
    static const int br[2][3][16] = {
        {{0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448, 0},
         {0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 0},
         {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0}},
        {{0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256, 0},
         {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0},
         {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0}}};
    static const int sr[4][3] = {{11025, 12000, 8000}, {0, 0, 0}, {22050, 24000, 16000}, {44100, 48000, 32000}};
    uint64_t pos = 0;
    bool id3 = false;
    const uint8_t* p = s.peek(0, 10);
    if (!p) return mismatch(T, "too short");
    if (std::memcmp(p, "ID3", 3) == 0 && p[3] >= 2 && p[3] <= 4 && !((p[6] | p[7] | p[8] | p[9]) & 0x80)) {
        uint32_t tag = (uint32_t(p[6]) << 21) | (uint32_t(p[7]) << 14) | (uint32_t(p[8]) << 7) | p[9];
        pos = 10 + tag + ((p[5] & 0x10) ? 10 : 0);
        id3 = true;
        for (int k = 0; k < 8192; ++k) { const uint8_t* z = s.peek(pos, 1); if (!z || z[0] != 0) break; ++pos; }
    }
    uint64_t frames = 0;
    bool cut = false;
    for (; frames < 10000000 && pos + 4 <= max; ++frames) {
        const uint8_t* h = s.peek(pos, 4);
        if (!h || h[0] != 0xFF || (h[1] & 0xE0) != 0xE0) break;
        int ver = (h[1] >> 3) & 3, layer = (h[1] >> 1) & 3, bi = h[2] >> 4, si = (h[2] >> 2) & 3, pad = (h[2] >> 1) & 1;
        if (ver == 1 || layer == 0 || bi == 0 || bi == 15 || si == 3) break;
        int vi = ver == 3 ? 0 : 1, li = 3 - layer;
        int64_t bitrate = int64_t(br[vi][li][bi]) * 1000, rate = sr[ver][si];
        uint64_t flen;
        if (li == 0) flen = uint64_t((12 * bitrate / rate + pad) * 4);
        else if (li == 2 && vi == 1) flen = uint64_t(72 * bitrate / rate + pad);
        else flen = uint64_t(144 * bitrate / rate + pad);
        if (flen < 21) break;
        if (pos + flen > max) { cut = true; break; } // last frame cut off
        pos += flen;
    }
    const uint8_t* t = pos + 128 <= max ? s.peek(pos, 3) : nullptr;
    if (t && std::memcmp(t, "TAG", 3) == 0) pos += 128;
    if ((id3 && frames >= 4) || frames >= 16) {
        if (cut) return truncated(T, pos, "audio stream ends in the middle of a frame");
        return make(T, Verification::StructureValid, pos, id3 ? 80 : 60);
    }
    return id3 && frames ? truncated(T, std::min(pos, max), "too few MPEG frames after ID3 tag") : mismatch(T, "no valid MPEG audio frames");
}

// ---------------------------------------------------------------- Text
bool text_block(const uint8_t* p, size_t n, size_t& text_len) {
    size_t bad = 0, i = 0;
    text_len = n;
    while (i < n) {
        uint8_t c = p[i];
        if (c == 0) {
            for (size_t k = i; k < n; ++k) if (p[k] != 0) return false;
            text_len = i;
            return true;
        }
        if (c < 0x80) {
            if (c < 0x20 && c != '\t' && c != '\n' && c != '\r' && c != 0x0C) ++bad;
            ++i;
            continue;
        }
        int need = (c >= 0xF0 && c <= 0xF4) ? 3 : (c >= 0xE0) ? 2 : (c >= 0xC2 && c <= 0xDF) ? 1 : -1;
        if (need < 0) { ++bad; ++i; continue; }
        size_t k = 1;
        for (; k <= size_t(need) && i + k < n; ++k) if ((p[i + k] & 0xC0) != 0x80) break;
        if (k <= size_t(need) && i + k < n) ++bad;
        i += k;
    }
    return bad * 50 <= n; // at most 2% suspicious bytes
}

Validation v_txt(BufferedSource& s, uint64_t max) {
    const FileType T = FileType::TXT;
    const uint8_t* p = s.peek(0, 2);
    if (p && ((p[0] == 0xFF && p[1] == 0xFE) || (p[0] == 0xFE && p[1] == 0xFF)))
        return make(T, Verification::NoValidator, std::min<uint64_t>(s.size(), max), 30, "UTF-16 text");
    uint64_t pos = 0;
    while (pos < max) {
        size_t n = size_t(std::min<uint64_t>(512, max - pos));
        const uint8_t* b = s.peek(pos, n);
        if (!b) break;
        size_t tl;
        if (!text_block(b, n, tl)) break;
        pos += tl;
        if (tl < n) break;
    }
    if (pos < 32) return mismatch(T, "not text");
    return make(T, Verification::NoValidator, pos, 30, "plain text has no structure to verify");
}

enum class Family { None, JPG, PNG, GIF, BMP, TIFF, PDF, OLE, ZIP, RAR, SEVENZ, BMFF, RIFF, MKV, MP3, TXT };
Family family_of(FileType t) {
    switch (t) {
    case FileType::JPG: return Family::JPG;
    case FileType::PNG: return Family::PNG;
    case FileType::GIF: return Family::GIF;
    case FileType::BMP: return Family::BMP;
    case FileType::TIFF: return Family::TIFF;
    case FileType::PDF: return Family::PDF;
    case FileType::DOC: case FileType::XLS: case FileType::PPT: case FileType::OLE: return Family::OLE;
    case FileType::DOCX: case FileType::XLSX: case FileType::PPTX: case FileType::ZIP: return Family::ZIP;
    case FileType::RAR: return Family::RAR;
    case FileType::SEVENZ: return Family::SEVENZ;
    case FileType::MP4: case FileType::MOV: return Family::BMFF;
    case FileType::AVI: case FileType::WAV: return Family::RIFF;
    case FileType::MKV: return Family::MKV;
    case FileType::MP3: return Family::MP3;
    case FileType::TXT: return Family::TXT;
    default: return Family::None;
    }
}

} // namespace

const char* type_ext(FileType t) { return kTypes[int(t) < int(FileType::COUNT) ? int(t) : 0].ext; }
const char* type_label(FileType t) { return kTypes[int(t) < int(FileType::COUNT) ? int(t) : 0].label; }
uint64_t default_max_size(FileType t) { return kTypes[int(t) < int(FileType::COUNT) ? int(t) : 0].max; }

FileType type_from_ext_token(const std::string& e0) {
    std::string e;
    for (char c : e0) e.push_back(char(std::tolower((unsigned char)c)));
    if (e == "jpeg" || e == "jpe" || e == "jfif") return FileType::JPG;
    if (e == "tiff") return FileType::TIFF;
    if (e == "m4v" || e == "m4a" || e == "3gp") return FileType::MP4;
    if (e == "webm") return FileType::MKV;
    for (int i = 1; i < int(FileType::COUNT); ++i) if (e == kTypes[i].ext) return FileType(i);
    return FileType::Unknown;
}

FileType type_from_extension(const std::string& name) {
    auto dot = name.find_last_of('.');
    if (dot == std::string::npos || dot + 1 >= name.size()) return FileType::Unknown;
    return type_from_ext_token(name.substr(dot + 1));
}

FileType match_signature(const uint8_t* h, size_t n) {
    auto eq = [&](size_t off, const char* sig, size_t len) { return off + len <= n && std::memcmp(h + off, sig, len) == 0; };
    if (n < 32) return FileType::Unknown; // every check below reads at most 32 bytes
    if (h[0] == 0xFF && h[1] == 0xD8 && h[2] == 0xFF && h[3] >= 0xC0) return FileType::JPG;
    if (eq(0, "\x89PNG\r\n\x1A\n", 8)) return FileType::PNG;
    if (eq(0, "GIF87a", 6) || eq(0, "GIF89a", 6)) return FileType::GIF;
    if (h[0] == 'B' && h[1] == 'M' && le32(h + 6) == 0) {
        uint32_t dib = le32(h + 14);
        if (dib == 12 || dib == 40 || dib == 52 || dib == 56 || dib == 64 || dib == 108 || dib == 124) return FileType::BMP;
    }
    if ((eq(0, "II*\0", 4) && le32(h + 4) >= 8) || (eq(0, "MM\0*", 4) && be32(h + 4) >= 8)) return FileType::TIFF;
    if (eq(0, "%PDF-", 5)) return FileType::PDF;
    if (eq(0, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8)) return FileType::OLE;
    if (eq(0, "PK\x03\x04", 4)) return FileType::ZIP;
    if (eq(0, "Rar!\x1A\x07\x00", 7) || eq(0, "Rar!\x1A\x07\x01\x00", 8)) return FileType::RAR;
    if (eq(0, "7z\xBC\xAF\x27\x1C", 6)) return FileType::SEVENZ;
    if (eq(4, "ftyp", 4) && be32(h) >= 8 && be32(h) <= 256) return std::memcmp(h + 8, "qt  ", 4) == 0 ? FileType::MOV : FileType::MP4;
    if ((eq(4, "moov", 4) || eq(4, "mdat", 4) || eq(4, "wide", 4)) && be32(h) >= 8 && printable4(h + 12)) return FileType::MOV;
    if (eq(0, "RIFF", 4) && eq(8, "AVI ", 4)) return FileType::AVI;
    if (eq(0, "RIFF", 4) && eq(8, "WAVE", 4)) return FileType::WAV;
    if (eq(0, "\x1A\x45\xDF\xA3", 4)) return FileType::MKV;
    if (eq(0, "ID3", 3) && h[3] >= 2 && h[3] <= 4 && h[4] != 0xFF) return FileType::MP3;
    return FileType::Unknown;
}

Validation validate_file(FileType claimed, Source& src, uint64_t max_len) {
    BufferedSource s(src);
    uint64_t max = std::min<uint64_t>(max_len ? max_len : src.size(), src.size());
    uint8_t head[64] = {};
    size_t hn = size_t(std::min<uint64_t>(64, max));
    if (hn == 0) return make(claimed, Verification::Zeroed, 0, 0, "empty");
    if (!s.read(0, head, hn)) return make(claimed, Verification::Unreadable, 0, 0, "first sector unreadable");
    FileType detected = match_signature(head, hn);
    FileType t = claimed;
    if (t == FileType::Unknown) t = detected;
    Family f = family_of(t);
    if (claimed != FileType::Unknown && claimed != FileType::TXT && family_of(detected) != f) {
        if (detected != FileType::Unknown)
            return make(claimed, Verification::Mismatch, 0, 0, std::string("contents are a ") + type_label(detected) + ", not the expected type");
        // MP3 files without an ID3 tag have no fixed signature.
        if (f != Family::MP3) return make(claimed, Verification::Mismatch, 0, 0, "expected file signature not found");
    }
    try {
        Validation r;
        switch (f) {
        case Family::JPG: r = v_jpeg(s, max); break;
        case Family::PNG: r = v_png(s, max); break;
        case Family::GIF: r = v_gif(s, max); break;
        case Family::BMP: r = v_bmp(s, max); break;
        case Family::TIFF: r = v_tiff(s, max); break;
        case Family::PDF: r = v_pdf(s, max); break;
        case Family::OLE: r = v_ole(s, max); break;
        case Family::ZIP: r = v_zip(s, max); break;
        case Family::RAR: r = v_rar(s, max); break;
        case Family::SEVENZ: r = v_7z(s, max); break;
        case Family::BMFF: r = v_bmff(s, max); break;
        case Family::RIFF: r = v_riff(s, max); break;
        case Family::MKV: r = v_mkv(s, max); break;
        case Family::MP3: r = v_mp3(s, max); break;
        case Family::TXT: r = v_txt(s, max); break;
        default: return make(FileType::Unknown, Verification::NoValidator, 0, 0, "no validator for this type");
        }
        // Keep the more specific claimed type when the refinement is generic.
        if (claimed != FileType::Unknown && (r.type == FileType::OLE || r.type == FileType::ZIP)) r.type = claimed;
        if (s.last_error() && r.verdict == Verification::Truncated) r.note += " (read errors encountered)";
        return r;
    } catch (const ParseError& e) {
        return truncated(t, 0, std::string("malformed: ") + e.what(), true);
    }
}

bool xml_well_formed(const std::vector<uint8_t>& x) { return xml_balanced(x); }

} // namespace arsh
