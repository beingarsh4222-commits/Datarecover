#pragma once
#include "common/checked.hpp"
#include "common/sha256.hpp"
#include "io/device.hpp"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace th {

inline std::string fixture_path(const std::string& name) { return std::string(ARSH_FIXTURE_DIR) + "/" + name; }

inline std::vector<uint8_t> read_file(const std::string& p) {
    std::ifstream f(std::filesystem::path(p), std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// Loads a sparse *.afx fixture into memory.
inline std::vector<uint8_t> load_afx(const std::string& name) {
    auto raw = read_file(fixture_path(name));
    if (raw.size() < 28 || std::memcmp(raw.data(), "ARSHFIX1", 8) != 0) throw std::runtime_error("bad fixture " + name);
    uint64_t total; uint32_t sector; uint64_t runs;
    std::memcpy(&total, raw.data() + 8, 8);
    std::memcpy(&sector, raw.data() + 16, 4);
    std::memcpy(&runs, raw.data() + 20, 8);
    std::vector<uint8_t> img(total, 0);
    size_t p = 28;
    for (uint64_t i = 0; i < runs; ++i) {
        uint64_t st; uint32_t cnt;
        std::memcpy(&st, raw.data() + p, 8);
        std::memcpy(&cnt, raw.data() + p + 8, 4);
        p += 12;
        std::memcpy(img.data() + st * sector, raw.data() + p, size_t(cnt) * sector);
        p += size_t(cnt) * sector;
    }
    return img;
}

struct ManifestRow { std::vector<std::string> f; };
inline std::vector<ManifestRow> manifest(const std::string& fixture, const std::string& kind) {
    std::ifstream in(std::filesystem::path(fixture_path("manifest.tsv")));
    std::vector<ManifestRow> out;
    std::string line;
    while (std::getline(in, line)) {
        std::vector<std::string> f;
        std::stringstream ss(line);
        std::string x;
        while (std::getline(ss, x, '\t')) f.push_back(x);
        if (f.size() >= 2 && f[0] == fixture && f[1] == kind) out.push_back({f});
    }
    return out;
}

inline std::string sha(const std::vector<uint8_t>& v) { return arsh::Sha256::hash_hex(v.data(), v.size()); }

// Wraps a device and injects failures: bad sectors (ReadError) and
// disconnection after N reads (DeviceGone).
class FaultDevice : public arsh::BlockDevice {
public:
    explicit FaultDevice(std::shared_ptr<arsh::BlockDevice> d) : d_(std::move(d)) {}
    uint64_t size() const override { return d_->size(); }
    uint32_t logical_sector_size() const override { return d_->logical_sector_size(); }
    arsh::IoResult read_at(uint64_t off, void* buf, size_t len) override {
        ++reads;
        if (gone || (gone_after >= 0 && reads > gone_after)) { gone = true; return {arsh::IoStatus::DeviceGone, 0, 19}; }
        uint64_t first = off / 512, last = (off + len - 1) / 512;
        for (uint64_t s : bad_sectors) if (s >= first && s <= last) return {arsh::IoStatus::ReadError, 0, 5};
        return d_->read_at(off, buf, len);
    }
    std::string path() const override { return d_->path(); }
    std::set<uint64_t> bad_sectors;
    int64_t gone_after = -1;
    int64_t reads = 0;
    bool gone = false;

private:
    std::shared_ptr<arsh::BlockDevice> d_;
};

inline std::shared_ptr<arsh::MemoryDevice> mem(std::vector<uint8_t> v) { return std::make_shared<arsh::MemoryDevice>(std::move(v)); }

struct TempDir {
    std::filesystem::path p;
    TempDir() {
        static std::atomic<int> n{0};
        p = std::filesystem::temp_directory_path() / ("arsh_test_" + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + "_" +
                                                      std::to_string(n++) + "_" + std::to_string(std::random_device{}()));
        std::filesystem::create_directories(p);
    }
    ~TempDir() { std::error_code ec; std::filesystem::remove_all(p, ec); }
    std::string str() const { return p.string(); }
    std::string file(const std::string& n) const { return (p / n).string(); }
};

inline void write_file(const std::string& p, const std::vector<uint8_t>& v) {
    std::ofstream f(std::filesystem::path(p), std::ios::binary);
    f.write(reinterpret_cast<const char*>(v.data()), std::streamsize(v.size()));
}

} // namespace th
