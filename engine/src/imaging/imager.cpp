#include "imager.hpp"
#include "../common/checked.hpp"
#include "../common/sha256.hpp"
#include "../platform/fileio.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace arsh {

namespace {

// UTF-8 path for iostreams (Windows narrow paths are ANSI otherwise).
std::filesystem::path u8p(const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); }

struct MapState {
    std::string source;
    uint64_t total = 0;
    uint32_t sector = 512;
    uint64_t next = 0;
    bool completed = false;
    std::string sha256;
    Sha256::State hash{};
    std::vector<BadRange> bad;
};

std::string hex(const void* p, size_t n) { return Sha256::to_hex(static_cast<const uint8_t*>(p), n); }
bool unhex(const std::string& s, void* out, size_t n) {
    if (s.size() != n * 2) return false;
    auto* o = static_cast<uint8_t*>(out);
    for (size_t i = 0; i < n; ++i) {
        auto v = [](char c) -> int { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
        int a = v(s[2 * i]), b = v(s[2 * i + 1]);
        if (a < 0 || b < 0) return false;
        o[i] = uint8_t(a * 16 + b);
    }
    return true;
}

bool save_map(const std::string& path, const MapState& m) {
    std::string tmp = path + ".tmp";
    {
        std::ofstream f(u8p(tmp), std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << "arsh-image-map 1\n";
        f << "source=" << m.source << "\n";
        f << "total=" << m.total << "\n";
        f << "sector=" << m.sector << "\n";
        f << "next=" << m.next << "\n";
        f << "completed=" << (m.completed ? 1 : 0) << "\n";
        f << "sha256=" << m.sha256 << "\n";
        f << "hashstate=" << hex(&m.hash, sizeof(m.hash)) << "\n";
        for (auto& b : m.bad) f << "bad=" << b.offset << "," << b.length << "\n";
        f.flush();
        if (!f) return false;
    }
    return rename_replace(tmp, path);
}

bool load_map(const std::string& path, MapState& m) {
    std::ifstream f(u8p(path), std::ios::binary);
    if (!f) return false;
    std::string line;
    if (!std::getline(f, line) || line != "arsh-image-map 1") return false;
    while (std::getline(f, line)) {
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        try {
            if (k == "source") m.source = v;
            else if (k == "total") m.total = std::stoull(v);
            else if (k == "sector") m.sector = uint32_t(std::stoul(v));
            else if (k == "next") m.next = std::stoull(v);
            else if (k == "completed") m.completed = v == "1";
            else if (k == "sha256") m.sha256 = v;
            else if (k == "hashstate") { if (!unhex(v, &m.hash, sizeof(m.hash))) return false; }
            else if (k == "bad") {
                auto c = v.find(',');
                if (c == std::string::npos) return false;
                m.bad.push_back({std::stoull(v.substr(0, c)), std::stoull(v.substr(c + 1))});
            }
        } catch (...) { return false; }
    }
    return m.total > 0 && m.next <= m.total;
}

void add_bad(std::vector<BadRange>& v, uint64_t off, uint64_t len) {
    if (!v.empty() && v.back().offset + v.back().length == off) v.back().length += len;
    else v.push_back({off, len});
}

void write_log(const std::string& path, const MapState& m, const std::string& status) {
    std::ofstream f(u8p(path), std::ios::binary | std::ios::trunc);
    f << "ARSH SSD RECOVERY PRO - disk image log\n";
    f << "source: " << m.source << "\n";
    f << "size: " << m.total << " bytes, sector " << m.sector << "\n";
    f << "status: " << status << "\n";
    f << "imaged: " << m.next << " bytes\n";
    uint64_t bad = 0;
    for (auto& b : m.bad) bad += b.length;
    f << "unreadable: " << bad << " bytes in " << m.bad.size() << " range(s) (zero-filled in image)\n";
    if (!m.sha256.empty()) f << "sha256: " << m.sha256 << "\n";
    for (auto& b : m.bad) f << "bad sector range: offset " << b.offset << " length " << b.length << "\n";
}

} // namespace

ImageResult create_image(BlockDevice& src, const std::string& image_path, const ImageOptions& opt, const ProgressFn& progress) {
    ImageResult res;
    res.map_path = image_path + ".arshmap";
    res.log_path = image_path + ".log";
    const uint32_t sector = std::max<uint32_t>(src.logical_sector_size(), 512);
    uint32_t block = std::max<uint32_t>(opt.block_size, sector);
    block -= block % sector;
    if (block > (64u << 20)) block = 64u << 20;
    res.total = src.size();

    if (!src.path().empty() && same_file(src.path(), image_path)) { res.error = "image path is the source itself"; return res; }

    MapState m;
    std::unique_ptr<OutFile> out;
    std::string err;
    Sha256 sh;
    if (opt.resume && file_exists(res.map_path) && file_exists(image_path)) {
        if (!load_map(res.map_path, m)) { res.error = "resume map is unreadable"; return res; }
        if (m.total != src.size() || m.sector != sector) { res.error = "resume map belongs to a different source"; return res; }
        if (m.completed) {
            res.status = ImageStatus::Completed; res.sha256 = m.sha256; res.bytes_done = m.total; res.bad_ranges = m.bad;
            for (auto& b : m.bad) res.bad_bytes += b.length;
            return res;
        }
        out = OutFile::open_existing(image_path, &err);
        if (!out) { res.error = err; return res; }
        sh.restore(m.hash);
        if (sh.state().total_len != m.next) { res.error = "resume state is inconsistent"; return res; }
    } else {
        if (file_exists(image_path)) { res.error = "image file already exists (will not overwrite)"; return res; }
        out = OutFile::create_new(image_path, &err);
        if (!out) { res.error = err; return res; }
        m.source = src.path();
        m.total = src.size();
        m.sector = sector;
        m.next = 0;
        m.hash = sh.state();
        if (!save_map(res.map_path, m)) { res.error = "cannot write resume map"; return res; }
    }

    std::vector<uint8_t> buf(block);
    uint64_t since_ckpt = 0;
    auto checkpoint = [&]() {
        out->flush();
        m.hash = sh.state();
        save_map(res.map_path, m);
        since_ckpt = 0;
    };

    while (m.next < m.total) {
        if (progress && !progress(m.next, m.total)) {
            checkpoint();
            write_log(res.log_path, m, "paused");
            res.status = ImageStatus::Paused;
            break;
        }
        size_t n = size_t(std::min<uint64_t>(block, m.total - m.next));
        IoResult r = src.read_at(m.next, buf.data(), n);
        if (r.status == IoStatus::DeviceGone) {
            checkpoint();
            write_log(res.log_path, m, "source removed");
            res.status = ImageStatus::DeviceRemoved;
            res.error = "source device was disconnected; reconnect it and resume";
            break;
        }
        if (r.status != IoStatus::Ok || r.bytes != n) {
            // Sector-level retry so only truly bad sectors are lost.
            for (size_t o = 0; o < n; o += sector) {
                size_t k = std::min<size_t>(sector, n - o);
                bool ok = false;
                for (uint32_t t = 0; t <= opt.retries && !ok; ++t) {
                    IoResult rr = src.read_at(m.next + o, buf.data() + o, k);
                    if (rr.status == IoStatus::DeviceGone) { r = rr; break; }
                    ok = rr.status == IoStatus::Ok && rr.bytes == k;
                }
                if (r.status == IoStatus::DeviceGone) break;
                if (!ok) { std::memset(buf.data() + o, 0, k); add_bad(m.bad, m.next + o, k); }
            }
            if (r.status == IoStatus::DeviceGone) {
                checkpoint();
                write_log(res.log_path, m, "source removed");
                res.status = ImageStatus::DeviceRemoved;
                res.error = "source device was disconnected; reconnect it and resume";
                break;
            }
        }
        if (!out->write_at(m.next, buf.data(), n)) {
            checkpoint();
            res.error = "write to image failed (destination full?)";
            res.status = ImageStatus::Failed;
            break;
        }
        sh.update(buf.data(), n);
        m.next += n;
        since_ckpt += n;
        if (since_ckpt >= uint64_t(opt.checkpoint_mb) << 20) checkpoint();
    }
    if (m.next == m.total && res.status != ImageStatus::Paused && res.status != ImageStatus::DeviceRemoved && res.error.empty()) {
        out->flush();
        m.sha256 = sh.finish_hex();
        m.completed = true;
        save_map(res.map_path, m);
        write_log(res.log_path, m, "completed");
        res.status = ImageStatus::Completed;
        res.sha256 = m.sha256;
    }
    out->close();
    res.bytes_done = m.next;
    res.bad_ranges = m.bad;
    for (auto& b : m.bad) res.bad_bytes += b.length;
    return res;
}

ImageVerify verify_image(const std::string& image_path, const ProgressFn& progress) {
    ImageVerify v;
    MapState m;
    if (load_map(image_path + ".arshmap", m) && m.completed) v.expected = m.sha256;
    std::unique_ptr<BlockDevice> dev;
    try { dev = open_read_only(image_path); } catch (const std::exception& e) { v.error = e.what(); return v; }
    Sha256 sh;
    std::vector<uint8_t> buf(4u << 20);
    uint64_t total = dev->size();
    for (uint64_t pos = 0; pos < total;) {
        if (progress && !progress(pos, total)) { v.error = "cancelled"; return v; }
        size_t n = size_t(std::min<uint64_t>(buf.size(), total - pos));
        IoResult r = dev->read_at(pos, buf.data(), n);
        if (r.status != IoStatus::Ok || r.bytes != n) { v.error = "image read error"; return v; }
        sh.update(buf.data(), n);
        pos += n;
    }
    v.computed = sh.finish_hex();
    v.ok = !v.expected.empty() && v.expected == v.computed;
    if (v.expected.empty()) v.error = "no acquisition hash recorded (image incomplete or map missing)";
    else if (!v.ok) v.error = "hash mismatch: image changed after acquisition";
    return v;
}

} // namespace arsh
