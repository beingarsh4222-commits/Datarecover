#include "apfs_refs.hpp"
#include "../common/bytes.hpp"
#include <algorithm>
#include <cstring>
#include <map>

namespace arsh {

uint64_t apfs_fletcher64(const uint8_t* b, size_t len) {
    uint64_t s1 = 0, s2 = 0;
    const uint64_t mod = 0xFFFFFFFFull;
    for (size_t i = 8; i + 4 <= len; i += 4) {
        uint32_t w = uint32_t(b[i]) | uint32_t(b[i + 1]) << 8 | uint32_t(b[i + 2]) << 16 | uint32_t(b[i + 3]) << 24;
        s1 = (s1 + w) % mod;
        s2 = (s2 + s1) % mod;
    }
    uint64_t c1 = mod - ((s1 + s2) % mod);
    uint64_t c2 = mod - ((s1 + c1) % mod);
    return (c2 << 32) | c1;
}

bool apfs_checksum_ok(const uint8_t* b, size_t len) {
    uint64_t stored = 0;
    for (int i = 7; i >= 0; --i) stored = (stored << 8) | b[i];
    return stored != 0 && stored == apfs_fletcher64(b, len);
}

ApfsContainerInfo read_apfs_container(BlockDevice& dev, uint64_t scan_limit) {
    auto first = read_bytes(dev, 0, 4096);
    ByteView v(first);
    require(v.equals(32, "NXSB", 4), "APFS container superblock (NXSB) missing");
    ApfsContainerInfo c;
    c.block_size = v.u32le(36);
    c.block_count = v.u64le(40);
    require(c.block_size >= 4096 && c.block_size <= 65536 && is_power_of_two(c.block_size), "APFS block size invalid");
    auto sb = read_bytes(dev, 0, c.block_size);
    require(apfs_checksum_ok(sb.data(), sb.size()), "APFS container superblock checksum mismatch");
    ByteView s(sb);
    uint32_t maxfs = std::min<uint32_t>(s.u32le(180), 100);
    for (uint32_t i = 0; i < maxfs; ++i) if (s.u64le(184 + 8 * size_t(i))) ++c.declared_volumes;
    // Volume superblocks are virtual objects (reached through the object map);
    // for identification they are located by signature and verified by checksum.
    std::map<std::string, ApfsVolumeInfo> by_uuid;
    uint64_t limit = std::min<uint64_t>(std::min<uint64_t>(dev.size(), scan_limit), c.block_count * c.block_size);
    std::vector<uint8_t> blk(c.block_size);
    for (uint64_t off = c.block_size; off + c.block_size <= limit; off += c.block_size) {
        IoResult r = dev.read_at(off, blk.data(), blk.size());
        if (r.status == IoStatus::DeviceGone) throw IoError(r.status, off, r.os_error, "device removed");
        if (r.status != IoStatus::Ok || std::memcmp(blk.data() + 32, "APSB", 4) != 0) continue;
        ByteView b(blk);
        if ((b.u32le(24) & 0xFFFF) != 0x0D || !apfs_checksum_ok(blk.data(), blk.size())) continue;
        ApfsVolumeInfo vi;
        vi.xid = b.u64le(16);
        vi.case_sensitive = !(b.u64le(56) & 0x1);           // APFS_INCOMPAT_CASE_INSENSITIVE
        vi.files = b.u64le(184);
        vi.directories = b.u64le(192);
        vi.encrypted = !(b.u64le(264) & 0x1);               // APFS_FS_UNENCRYPTED
        std::string name(reinterpret_cast<const char*>(blk.data() + 0x2C0), 256);
        vi.name = name.substr(0, name.find('\0'));
        vi.role = b.u16le(0x3C4);
        std::string uuid(reinterpret_cast<const char*>(blk.data() + 240), 16);
        auto it = by_uuid.find(uuid);
        if (it == by_uuid.end() || it->second.xid < vi.xid) by_uuid[uuid] = vi;
    }
    for (auto& kv : by_uuid) c.volumes.push_back(kv.second);
    std::sort(c.volumes.begin(), c.volumes.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
    return c;
}

RefsInfo read_refs_boot(BlockDevice& dev) {
    auto b = read_bytes(dev, 0, 512);
    ByteView v(b);
    require(v.equals(3, "ReFS", 4) && v.equals(16, "FSRS", 4), "ReFS boot sector missing");
    RefsInfo r;
    r.sectors = v.u64le(0x18);
    r.bytes_per_sector = v.u32le(0x20);
    uint32_t spc = v.u32le(0x24);
    r.major = v.u8(0x28);
    r.minor = v.u8(0x29);
    require(r.bytes_per_sector >= 512 && r.bytes_per_sector <= 4096 && is_power_of_two(r.bytes_per_sector), "ReFS sector size invalid");
    require(spc >= 1 && spc <= 1024 && is_power_of_two(spc), "ReFS cluster size invalid");
    r.cluster_size = r.bytes_per_sector * spc;
    return r;
}

static const char* apfs_role(uint16_t r) {
    switch (r) {
    case 0x0001: return "System";
    case 0x0002: return "User";
    case 0x0004: return "Recovery";
    case 0x0008: return "VM";
    case 0x0010: return "Preboot";
    case 0x0040: return "Data";
    case 0x00C0: return "Update";
    default: return r ? "other" : "";
    }
}

std::string describe_apfs(const ApfsContainerInfo& c) {
    std::string s = "APFS container (" + std::to_string(c.block_size) + "-byte blocks, " + std::to_string(c.volumes.size()) +
                    " volume(s) found, " + std::to_string(c.declared_volumes) + " declared)";
    for (auto& v : c.volumes) {
        s += "; volume \"" + v.name + "\"";
        if (*apfs_role(v.role)) s += std::string(" [") + apfs_role(v.role) + "]";
        s += v.encrypted ? " encrypted (FileVault)" : " not encrypted";
        s += ", " + std::to_string(v.files) + " files";
    }
    s += ". Listing and recovering files by name from APFS is not supported by this version: use Deep Scan to recover files by content"
         " (encrypted APFS volumes cannot be recovered without the password, by any method).";
    return s;
}

std::string describe_refs(const RefsInfo& r) {
    return "ReFS " + std::to_string(r.major) + "." + std::to_string(r.minor) + " volume (" + std::to_string(r.cluster_size) +
           "-byte clusters). Listing and recovering files by name from ReFS is not supported by this version: use Deep Scan to recover files by content.";
}

} // namespace arsh
