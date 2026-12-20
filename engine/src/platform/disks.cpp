#include "disks.hpp"
#include "utf.hpp"
#include <algorithm>
#include <cstring>
#include <map>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#else
#include <dirent.h>
#include <fstream>
#include <sstream>
#endif

namespace arsh {

#ifdef _WIN32

static std::string trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && s[i] == ' ') ++i;
    return s.substr(i);
}

static std::string bus_name(STORAGE_BUS_TYPE t) {
    switch (t) {
    case BusTypeUsb: return "USB";
    case BusTypeNvme: return "NVMe";
    case BusTypeSata: return "SATA";
    case BusTypeAta: return "ATA";
    case BusTypeScsi: return "SCSI";
    case BusTypeSas: return "SAS";
    case BusTypeSd: return "SD";
    case BusTypeMmc: return "MMC";
    case BusTypeRAID: return "RAID";
    case BusTypeVirtual: return "Virtual";
    case BusTypeFileBackedVirtual: return "VHD";
    case BusType1394: return "FireWire";
    case BusTypeSpaces: return "Storage Spaces";
    default: return "Other";
    }
}

std::vector<DiskInfo> enumerate_disks() {
    std::vector<DiskInfo> out;
    std::map<int64_t, size_t> by_no;
    for (int i = 0; i < 64; ++i) {
        std::wstring p = L"\\\\.\\PhysicalDrive" + std::to_wstring(i);
        // Zero access rights: query-only handle, cannot read or write data.
        HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        DiskInfo d;
        d.number = i;
        d.path = "\\\\.\\PhysicalDrive" + std::to_string(i);
        DWORD br = 0;
        STORAGE_PROPERTY_QUERY q{};
        q.PropertyId = StorageDeviceProperty;
        q.QueryType = PropertyStandardQuery;
        std::vector<uint8_t> buf(4096);
        if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), buf.data(), DWORD(buf.size()), &br, nullptr)) {
            auto* dd = reinterpret_cast<STORAGE_DEVICE_DESCRIPTOR*>(buf.data());
            auto str = [&](DWORD off) { return off && off < br ? trim(reinterpret_cast<const char*>(buf.data() + off)) : std::string(); };
            std::string vendor = str(dd->VendorIdOffset), product = str(dd->ProductIdOffset);
            d.model = trim(vendor.empty() ? product : vendor + " " + product);
            d.serial = str(dd->SerialNumberOffset);
            d.bus = bus_name(dd->BusType);
            d.removable = dd->RemovableMedia != 0;
            d.external = d.removable || dd->BusType == BusTypeUsb || dd->BusType == BusTypeSd || dd->BusType == BusTypeMmc;
        }
        q.PropertyId = StorageDeviceSeekPenaltyProperty;
        DEVICE_SEEK_PENALTY_DESCRIPTOR sp{};
        if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), &sp, sizeof(sp), &br, nullptr))
            d.ssd = !sp.IncursSeekPenalty;
        q.PropertyId = StorageDeviceTrimProperty;
        DEVICE_TRIM_DESCRIPTOR tr{};
        if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), &tr, sizeof(tr), &br, nullptr))
            d.trim = tr.TrimEnabled != 0;
        q.PropertyId = StorageAccessAlignmentProperty;
        STORAGE_ACCESS_ALIGNMENT_DESCRIPTOR al{};
        if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), &al, sizeof(al), &br, nullptr)) {
            if (al.BytesPerLogicalSector) d.logical_sector = al.BytesPerLogicalSector;
            if (al.BytesPerPhysicalSector) d.physical_sector = al.BytesPerPhysicalSector;
        }
        DISK_GEOMETRY_EX geo{};
        if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, nullptr, 0, &geo, sizeof(geo), &br, nullptr)) {
            d.size = uint64_t(geo.DiskSize.QuadPart);
            if (!al.BytesPerLogicalSector && geo.Geometry.BytesPerSector) d.logical_sector = geo.Geometry.BytesPerSector;
        }
        CloseHandle(h);
        by_no[i] = out.size();
        out.push_back(d);
    }

    wchar_t sysdir[MAX_PATH] = {};
    GetWindowsDirectoryW(sysdir, MAX_PATH);
    wchar_t sysdrive = towupper(sysdir[0]);

    wchar_t vname[MAX_PATH];
    HANDLE fv = FindFirstVolumeW(vname, MAX_PATH);
    if (fv != INVALID_HANDLE_VALUE) {
        do {
            std::wstring guid = vname;
            std::wstring dev = guid;
            if (!dev.empty() && dev.back() == L'\\') dev.pop_back();
            HANDLE h = CreateFileW(dev.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h == INVALID_HANDLE_VALUE) continue;
            std::vector<uint8_t> buf(sizeof(VOLUME_DISK_EXTENTS) + 16 * sizeof(DISK_EXTENT));
            DWORD br = 0;
            bool ok = DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, buf.data(), DWORD(buf.size()), &br, nullptr);
            CloseHandle(h);
            if (!ok) continue;
            auto* ext = reinterpret_cast<VOLUME_DISK_EXTENTS*>(buf.data());
            VolumeInfo v;
            wchar_t names[1024] = {};
            DWORD len = 0;
            if (GetVolumePathNamesForVolumeNameW(guid.c_str(), names, 1024, &len) && names[0]) v.mount = wide_to_utf8(names);
            wchar_t label[MAX_PATH + 1] = {}, fs[MAX_PATH + 1] = {};
            if (GetVolumeInformationW(guid.c_str(), label, MAX_PATH, nullptr, nullptr, nullptr, fs, MAX_PATH)) {
                v.label = wide_to_utf8(label);
                v.fs = wide_to_utf8(fs);
            }
            for (DWORD k = 0; k < ext->NumberOfDiskExtents; ++k) {
                auto it = by_no.find(ext->Extents[k].DiskNumber);
                if (it == by_no.end()) continue;
                VolumeInfo vv = v;
                vv.offset = uint64_t(ext->Extents[k].StartingOffset.QuadPart);
                vv.length = uint64_t(ext->Extents[k].ExtentLength.QuadPart);
                out[it->second].volumes.push_back(vv);
                if (!v.mount.empty() && towupper(names[0]) == sysdrive) out[it->second].system = true;
            }
        } while (FindNextVolumeW(fv, vname, MAX_PATH));
        FindVolumeClose(fv);
    }
    return out;
}

#else

static std::string read_line(const std::string& p) {
    std::ifstream f(p);
    std::string s;
    std::getline(f, s);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\n')) s.pop_back();
    return s;
}

std::vector<DiskInfo> enumerate_disks() {
    std::vector<DiskInfo> out;
    DIR* d = opendir("/sys/block");
    if (!d) return out;
    std::map<std::string, std::string> mounts;
    {
        std::ifstream m("/proc/mounts");
        std::string dev, mnt, fs, rest;
        while (m >> dev >> mnt >> fs && std::getline(m, rest)) mounts[dev] = mnt + "|" + fs;
    }
    while (dirent* e = readdir(d)) {
        std::string n = e->d_name;
        if (n == "." || n == ".." || n.rfind("ram", 0) == 0 || n.rfind("zram", 0) == 0) continue;
        std::string base = "/sys/block/" + n;
        DiskInfo di;
        di.path = "/dev/" + n;
        di.size = std::strtoull(read_line(base + "/size").c_str(), nullptr, 10) * 512;
        if (di.size == 0) continue;
        di.model = read_line(base + "/device/model");
        di.serial = read_line(base + "/device/serial");
        di.removable = read_line(base + "/removable") == "1";
        di.ssd = read_line(base + "/queue/rotational") == "0";
        di.trim = std::strtoull(read_line(base + "/queue/discard_max_bytes").c_str(), nullptr, 10) > 0;
        di.logical_sector = uint32_t(std::strtoul(read_line(base + "/queue/logical_block_size").c_str(), nullptr, 10));
        di.physical_sector = uint32_t(std::strtoul(read_line(base + "/queue/physical_block_size").c_str(), nullptr, 10));
        if (!di.logical_sector) di.logical_sector = 512;
        if (!di.physical_sector) di.physical_sector = di.logical_sector;
        di.bus = n.rfind("nvme", 0) == 0 ? "NVMe" : n.rfind("loop", 0) == 0 ? "Loop" : n.rfind("mmc", 0) == 0 ? "SD" : "SCSI/SATA";
        di.external = di.removable;
        DIR* pd = opendir(base.c_str());
        if (pd) {
            while (dirent* pe = readdir(pd)) {
                std::string pn = pe->d_name;
                if (pn.rfind(n, 0) != 0) continue;
                VolumeInfo v;
                v.offset = std::strtoull(read_line(base + "/" + pn + "/start").c_str(), nullptr, 10) * 512;
                v.length = std::strtoull(read_line(base + "/" + pn + "/size").c_str(), nullptr, 10) * 512;
                auto it = mounts.find("/dev/" + pn);
                if (it != mounts.end()) {
                    v.mount = it->second.substr(0, it->second.find('|'));
                    v.fs = it->second.substr(it->second.find('|') + 1);
                    if (v.mount == "/") di.system = true;
                }
                di.volumes.push_back(v);
            }
            closedir(pd);
        }
        auto it = mounts.find(di.path);
        if (it != mounts.end() && it->second.rfind("/|", 0) == 0) di.system = true;
        out.push_back(di);
    }
    closedir(d);
    std::sort(out.begin(), out.end(), [](const DiskInfo& a, const DiskInfo& b) { return a.path < b.path; });
    for (size_t i = 0; i < out.size(); ++i) out[i].number = int64_t(i);
    return out;
}

#endif

} // namespace arsh
