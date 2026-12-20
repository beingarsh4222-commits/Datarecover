#include "source.hpp"
#include "../common/checked.hpp"
#include <algorithm>
#include <cstring>

namespace arsh {

bool BufferedSource::fill(uint64_t off, size_t len) {
    if (off >= base_ && range_within(off - base_, len, buf_.size())) return true;
    uint64_t sz = in_.size();
    if (!range_within(off, len, sz)) return false;
    size_t want = std::max(win_, len);
    want = size_t(std::min<uint64_t>(want, sz - off));
    buf_.resize(want);
    if (!in_.read(off, buf_.data(), want)) {
        // Retry with the exact length (the window may cover a bad region).
        buf_.resize(len);
        if (!in_.read(off, buf_.data(), len)) { buf_.clear(); error_ = true; return false; }
    }
    base_ = off;
    return true;
}

const uint8_t* BufferedSource::peek(uint64_t off, size_t len) {
    if (!fill(off, len)) return nullptr;
    return buf_.data() + (off - base_);
}

bool BufferedSource::read(uint64_t off, void* buf, size_t len) {
    if (len > win_) return in_.read(off, buf, len);
    const uint8_t* p = peek(off, len);
    if (!p) return false;
    std::memcpy(buf, p, len);
    return true;
}

uint64_t BufferedSource::find(uint64_t from, uint64_t to, const void* pat, size_t plen) {
    to = std::min(to, size());
    const uint8_t* pp = static_cast<const uint8_t*>(pat);
    uint64_t pos = from;
    while (pos + plen <= to) {
        size_t span = size_t(std::min<uint64_t>(win_, to - pos));
        if (span < plen) break;
        const uint8_t* p = peek(pos, span);
        if (!p) return UINT64_MAX;
        const uint8_t* end = p + span - plen + 1;
        const uint8_t* q = p;
        while (q < end) {
            q = static_cast<const uint8_t*>(std::memchr(q, pp[0], size_t(end - q)));
            if (!q) break;
            if (std::memcmp(q, pp, plen) == 0) return pos + uint64_t(q - p);
            ++q;
        }
        pos += span - plen + 1;
    }
    return UINT64_MAX;
}

bool DeviceSource::read(uint64_t off, void* buf, size_t len) {
    if (!range_within(off, len, len_)) return false;
    IoResult r = d_.read_at(base_ + off, buf, len);
    if (r.status == IoStatus::DeviceGone) throw IoError(r.status, base_ + off, r.os_error, "device removed");
    return r.status == IoStatus::Ok && r.bytes == len;
}

ExtentSource::ExtentSource(BlockDevice& d, const FsEntry& e) : d_(d), e_(e), size_(e.size) {}

bool ExtentSource::read(uint64_t off, void* buf, size_t len) {
    if (!range_within(off, len, size_)) return false;
    uint8_t* out = static_cast<uint8_t*>(buf);
    if (e_.resident) {
        if (!range_within(off, len, e_.resident_data.size())) return false;
        std::memcpy(out, e_.resident_data.data() + off, len);
        return true;
    }
    uint64_t logical = 0;
    size_t done = 0;
    bool ok = true;
    for (const Extent& x : e_.extents) {
        if (done == len) break;
        uint64_t want = off + done;
        if (want >= logical + x.length) { logical += x.length; continue; }
        uint64_t in = want - logical;
        size_t n = size_t(std::min<uint64_t>(x.length - in, len - done));
        if (x.sparse) {
            std::memset(out + done, 0, n);
        } else {
            IoResult r = d_.read_at(x.offset + in, out + done, n);
            if (r.status == IoStatus::DeviceGone) { gone_ = true; return false; }
            if (r.status != IoStatus::Ok || r.bytes != n) {
                if (!tolerant_) return false;
                // Zero-fill sector by sector, keeping whatever is readable.
                for (size_t s = 0; s < n; s += 512) {
                    size_t k = std::min<size_t>(512, n - s);
                    IoResult rr = d_.read_at(x.offset + in + s, out + done + s, k);
                    if (rr.status == IoStatus::DeviceGone) { gone_ = true; return false; }
                    if (rr.status != IoStatus::Ok || rr.bytes != k) { std::memset(out + done + s, 0, k); unreadable_ += k; }
                }
            }
        }
        done += n;
        logical += x.length;
    }
    if (done < len) {
        // Extents shorter than the file size: missing tail.
        if (!tolerant_) return false;
        std::memset(out + done, 0, len - done);
        unreadable_ += len - done;
        ok = true;
    }
    // Bytes past the valid data length are defined to read as zero.
    if (e_.valid_size != UINT64_MAX && off + len > e_.valid_size) {
        uint64_t z = off >= e_.valid_size ? 0 : e_.valid_size - off;
        std::memset(out + z, 0, size_t(len - z));
    }
    return ok;
}

bool MemorySource::read(uint64_t off, void* buf, size_t len) {
    if (!range_within(off, len, n_)) return false;
    std::memcpy(buf, p_ + off, len);
    return true;
}

FileSource::FileSource(const std::string& path) {
    try { dev_ = open_read_only(path); } catch (...) { dev_.reset(); }
}
FileSource::~FileSource() = default;
uint64_t FileSource::size() const { return dev_ ? dev_->size() : 0; }
bool FileSource::read(uint64_t off, void* buf, size_t len) {
    if (!dev_ || !range_within(off, len, dev_->size())) return false;
    IoResult r = dev_->read_at(off, buf, len);
    return r.status == IoStatus::Ok && r.bytes == len;
}

} // namespace arsh
