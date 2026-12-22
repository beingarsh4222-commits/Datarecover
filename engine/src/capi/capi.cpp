// C ABI over the engine. Every entry point catches all exceptions: nothing
// propagates across the managed/native boundary.
#define ARSH_ENGINE_BUILD 1
#include "arsh/arsh_engine.h"
#include "../carve/carver.hpp"
#include "../common/checked.hpp"
#include "../common/json.hpp"
#include "../fs/exfat.hpp"
#include "../fs/fat32.hpp"
#include "../fs/ntfs.hpp"
#include "../fs/partition.hpp"
#include "../fs/lostpart.hpp"
#include "../fs/ext4.hpp"
#include "../fs/hfsplus.hpp"
#include "../fs/apfs_refs.hpp"
#include "../imaging/imager.hpp"
#include "../platform/disks.hpp"
#include "../platform/fileio.hpp"
#include "../recovery/recovery.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <sstream>

using namespace arsh;

namespace {

// Serialises access: the managed UI may preview while a scan runs.
class LockedDevice : public BlockDevice {
public:
    explicit LockedDevice(std::unique_ptr<BlockDevice> d) : d_(std::move(d)) {}
    uint64_t size() const override { return d_->size(); }
    uint32_t logical_sector_size() const override { return d_->logical_sector_size(); }
    uint32_t physical_sector_size() const override { return d_->physical_sector_size(); }
    IoResult read_at(uint64_t off, void* buf, size_t len) override {
        std::lock_guard<std::mutex> g(m_);
        return d_->read_at(off, buf, len);
    }
    std::string path() const override { return d_->path(); }
    bool is_physical_disk() const override { return d_->is_physical_disk(); }
    int64_t physical_disk_number() const override { return d_->physical_disk_number(); }

private:
    std::unique_ptr<BlockDevice> d_;
    std::mutex m_;
};

char* dup(const std::string& s) {
    char* p = static_cast<char*>(std::malloc(s.size() + 1));
    if (p) std::memcpy(p, s.c_str(), s.size() + 1);
    return p;
}

int fail(char** out, int code, const std::string& msg) {
    if (out) {
        JsonWriter w;
        w.begin_object().kv("code", code).kv("error", msg).end_object();
        *out = dup(w.str());
    }
    return code;
}

int io_code(const IoError& e) {
    if (e.status == IoStatus::DeviceGone) return ARSH_E_DEVICE_REMOVED;
    return ARSH_E_IO;
}

#define GUARD_BEGIN try {
#define GUARD_END(out)                                                                  \
    }                                                                                   \
    catch (const IoError& e) { return fail(out, io_code(e), e.what()); }                \
    catch (const ParseError& e) { return fail(out, ARSH_E_PARSE, e.what()); }           \
    catch (const std::bad_alloc&) { return fail(out, ARSH_E_INTERNAL, "out of memory"); } \
    catch (const std::exception& e) { return fail(out, ARSH_E_INTERNAL, e.what()); }    \
    catch (...) { return fail(out, ARSH_E_INTERNAL, "unknown error"); }

ProgressFn wrap(arsh_progress_cb cb, void* user) {
    if (!cb) return {};
    return [cb, user](uint64_t d, uint64_t t) { return cb(user, d, t) != 0; };
}

bool looks_raw(const std::string& p) {
#ifdef _WIN32
    return p.rfind("\\\\.\\", 0) == 0 || p.rfind("\\\\?\\GLOBALROOT", 0) == 0 || p.rfind("\\\\?\\globalroot", 0) == 0;
#else
    return p.rfind("/dev/", 0) == 0;
#endif
}

void write_extents(JsonWriter& w, const std::vector<Extent>& ex, uint64_t base) {
    w.key("extents").begin_array();
    size_t n = 0;
    for (auto& x : ex) {
        if (++n > 64) break; // keep the JSON small; full list stays native
        w.begin_object().kv("offset", x.sparse ? uint64_t(0) : base + x.offset).kv("length", x.length).kv("sparse", x.sparse).end_object();
    }
    w.end_array();
    w.kv("extent_count", uint64_t(ex.size()));
}

} // namespace

struct arsh_source {
    std::shared_ptr<BlockDevice> dev;
    bool raw = false;
};

struct arsh_scan {
    std::shared_ptr<BlockDevice> source;
    std::shared_ptr<BlockDevice> volume;
    uint64_t base = 0;
    FsScanResult result;
};

extern "C" {

static void write_avail(JsonWriter& w, const VerifyResult& v) {
    const Availability& a = v.avail;
    w.kv("status", recovery_status_name(v.status)).kv("confidence", v.confidence).kv("basis", v.basis)
        .kv("analyzed", a.complete);
    if (a.complete)
        w.kv("data_bytes", a.readable_nonzero).kv("zero_bytes", a.zero_bytes).kv("unreadable_bytes", a.unreadable)
            .kv("missing_bytes", a.missing).kv("sparse_bytes", a.sparse).kv("zero_regions", a.zero_regions)
            .kv("first_zero_offset", a.first_zero == UINT64_MAX ? int64_t(-1) : int64_t(a.first_zero));
}

ARSH_API const char* ARSH_CALL arsh_version(void) { return "ARSH Recovery Engine 1.1.0"; }
ARSH_API void ARSH_CALL arsh_free(char* p) { std::free(p); }

ARSH_API int ARSH_CALL arsh_list_disks(char** out_json) {
    if (!out_json) return ARSH_E_INVALID_ARG;
    GUARD_BEGIN
    auto disks = enumerate_disks();
    JsonWriter w;
    w.begin_array();
    for (auto& d : disks) {
        w.begin_object()
            .kv("number", d.number).kv("path", d.path).kv("model", d.model).kv("serial", d.serial).kv("bus", d.bus)
            .kv("size", d.size).kv("logical_sector", d.logical_sector).kv("physical_sector", d.physical_sector)
            .kv("removable", d.removable).kv("external", d.external).kv("ssd", d.ssd).kv("trim", d.trim)
            .kv("system", d.system);
        w.key("volumes").begin_array();
        for (auto& v : d.volumes)
            w.begin_object().kv("mount", v.mount).kv("label", v.label).kv("fs", v.fs).kv("offset", v.offset).kv("length", v.length).end_object();
        w.end_array().end_object();
    }
    w.end_array();
    *out_json = dup(w.str());
    return ARSH_OK;
    GUARD_END(out_json)
}

ARSH_API int ARSH_CALL arsh_open(const char* path, uint32_t flags, arsh_source** out, char** err) {
    if (!path || !out) return fail(err, ARSH_E_INVALID_ARG, "invalid argument");
    *out = nullptr;
    GUARD_BEGIN
    std::string p = path;
    bool raw = looks_raw(p);
    if (raw && !(flags & ARSH_OPEN_CONSENT_GIVEN))
        return fail(err, ARSH_E_CONSENT_REQUIRED, "explicit user consent is required before accessing a physical disk");
    std::unique_ptr<BlockDevice> d;
    try {
        d = open_read_only(p);
    } catch (const IoError& e) {
        std::string m = e.what();
        return fail(err, m.find("access denied") != std::string::npos ? ARSH_E_ACCESS_DENIED : io_code(e), m);
    }
    if (d->size() == 0) return fail(err, ARSH_E_IO, "source has zero size (no media?)");
    auto* s = new arsh_source();
    s->dev = std::make_shared<LockedDevice>(std::move(d));
    s->raw = raw;
    *out = s;
    return ARSH_OK;
    GUARD_END(err)
}

ARSH_API void ARSH_CALL arsh_close(arsh_source* src) { delete src; }

ARSH_API int ARSH_CALL arsh_source_info(arsh_source* src, char** out_json) {
    if (!src || !out_json) return ARSH_E_INVALID_ARG;
    GUARD_BEGIN
    std::vector<std::string> warn;
    auto parts = read_partitions(*src->dev, &warn);
    JsonWriter w;
    w.begin_object()
        .kv("path", src->dev->path()).kv("size", src->dev->size())
        .kv("logical_sector", src->dev->logical_sector_size()).kv("physical_sector", src->dev->physical_sector_size())
        .kv("is_disk", src->dev->is_physical_disk()).kv("disk_number", src->dev->physical_disk_number());
    w.key("partitions").begin_array();
    for (auto& p : parts) {
        w.begin_object().kv("index", p.index).kv("scheme", p.scheme).kv("offset", p.offset).kv("length", p.length)
            .kv("type", p.type_name).kv("gpt_type", p.gpt_type).kv("name", p.gpt_name).kv("mbr_type", uint32_t(p.mbr_type))
            .kv("fs", fs_name(p.fs)).kv("aligned_4k", p.offset % 4096 == 0)
            .kv("aligned_physical", p.offset % std::max<uint32_t>(src->dev->physical_sector_size(), 512) == 0)
            .end_object();
    }
    w.end_array();
    w.key("warnings").begin_array();
    for (auto& s : warn) w.value(s);
    w.end_array().end_object();
    *out_json = dup(w.str());
    return ARSH_OK;
    GUARD_END(out_json)
}

ARSH_API int ARSH_CALL arsh_find_partitions(arsh_source* src, uint64_t start, uint64_t end, arsh_progress_cb progress,
                                            void* user, char** out_json) {
    if (!src || !out_json) return ARSH_E_INVALID_ARG;
    GUARD_BEGIN
    if (end == 0 || end > src->dev->size()) end = src->dev->size();
    if (start >= end) return fail(out_json, ARSH_E_INVALID_ARG, "empty search range");
    bool cancelled = false;
    auto found = find_lost_partitions(*src->dev, start, end, wrap(progress, user), &cancelled);
    JsonWriter w;
    w.begin_object().key("partitions").begin_array();
    for (auto& p : found)
        w.begin_object().kv("offset", p.offset).kv("length", p.length).kv("fs", fs_name(p.fs)).kv("label", p.label)
            .kv("found_by", p.found_by).kv("in_table", p.in_table).kv("table_index", p.table_index)
            .kv("overlaps_table", p.overlaps_table).kv("truncated", p.truncated).kv("evidence", p.evidence).end_object();
    w.end_array().kv("cancelled", cancelled).end_object();
    *out_json = dup(w.str());
    return cancelled ? ARSH_E_CANCELLED : ARSH_OK;
    GUARD_END(out_json)
}

ARSH_API int ARSH_CALL arsh_read(arsh_source* src, uint64_t offset, void* buf, uint32_t len, uint32_t* out_read) {
    if (!src || !buf || len > (16u << 20)) return ARSH_E_INVALID_ARG;
    if (out_read) *out_read = 0;
    if (offset >= src->dev->size()) return ARSH_E_INVALID_ARG;
    IoResult r = src->dev->read_at(offset, buf, len);
    if (r.status == IoStatus::DeviceGone) return ARSH_E_DEVICE_REMOVED;
    if (r.status != IoStatus::Ok) return ARSH_E_IO;
    if (out_read) *out_read = uint32_t(r.bytes);
    return ARSH_OK;
}

ARSH_API int ARSH_CALL arsh_fs_scan(arsh_source* src, uint64_t voff, uint64_t vlen, uint32_t flags, arsh_progress_cb progress,
                                    arsh_item_cb on_item, void* user, arsh_scan** out_scan, char** out_summary) {
    if (!src || !out_scan) return fail(out_summary, ARSH_E_INVALID_ARG, "invalid argument");
    *out_scan = nullptr;
    GUARD_BEGIN
    if (vlen == 0) vlen = src->dev->size() - std::min(voff, src->dev->size());
    if (!range_within(voff, 1, src->dev->size())) return fail(out_summary, ARSH_E_INVALID_ARG, "volume offset outside source");
    auto vol = std::make_shared<SubDevice>(src->dev, voff, vlen);
    FsKind k = detect_filesystem(*vol, 0);
    auto pf = wrap(progress, user);
    auto sc = std::make_unique<arsh_scan>();
    sc->source = src->dev;
    sc->volume = vol;
    sc->base = voff;
    switch (k) {
    case FsKind::NTFS: sc->result = scan_ntfs(*vol, pf); break;
    case FsKind::FAT32:
    case FsKind::FAT16:
    case FsKind::FAT12: sc->result = scan_fat(*vol, pf); break;
    case FsKind::ExFAT: sc->result = scan_exfat(*vol, pf); break;
    case FsKind::Ext4: sc->result = scan_ext4(*vol, pf); break;
    case FsKind::HFSPlus: sc->result = scan_hfsplus(*vol, pf); break;
    case FsKind::APFS:
        return fail(out_summary, ARSH_E_PARSE, describe_apfs(read_apfs_container(*vol)));
    case FsKind::ReFS:
        return fail(out_summary, ARSH_E_PARSE, describe_refs(read_refs_boot(*vol)));
    case FsKind::BitLocker:
        return fail(out_summary, ARSH_E_PARSE, "volume is BitLocker-encrypted; unlock it in Windows and scan the unlocked volume");
    default:
        // Damaged boot sector: try each parser (they fall back to backups).
        try { sc->result = scan_ntfs(*vol, pf); k = FsKind::NTFS; }
        catch (const ParseError&) {
            try { sc->result = scan_exfat(*vol, pf); k = FsKind::ExFAT; }
            catch (const ParseError&) {
                try { sc->result = scan_fat(*vol, pf); k = sc->result.kind; }
                catch (const ParseError&) {
                    return fail(out_summary, ARSH_E_PARSE, "no supported filesystem found (NTFS, FAT12/16/32, exFAT, ext2/3/4, HFS+); use Deep Scan");
                }
            }
        }
    }
    uint64_t emitted = 0, deleted = 0;
    for (size_t i = 0; i < sc->result.entries.size(); ++i) {
        FsEntry& e = sc->result.entries[i];
        if (e.deleted) ++deleted;
        if ((flags & ARSH_SCAN_DELETED_ONLY) && !e.deleted) continue;
        VerifyResult qv;
        if ((flags & ARSH_SCAN_QUICK_VERIFY) && e.deleted && !e.is_dir) {
            qv = verify_entry(*vol, e, false);
            e.verification = qv.verdict;
            if (!qv.note.empty() && e.note.empty()) e.note = qv.note;
        }
        if (on_item) {
            JsonWriter w;
            w.begin_object().kv("index", uint64_t(i)).kv("id", e.id).kv("name", e.name).kv("path", e.path)
                .kv("is_dir", e.is_dir).kv("deleted", e.deleted).kv("size", e.size).kv("created", e.created)
                .kv("modified", e.modified).kv("compressed", e.compressed).kv("encrypted", e.encrypted)
                .kv("alloc_conflict", e.alloc_conflict).kv("stream", e.is_stream).kv("size_unknown", e.size_unknown).kv("compression_unit", e.compression_unit).kv("assumed_contiguous", e.assumed_contiguous).kv("orphan", e.orphan)
                .kv("resident", e.resident).kv("verification", verification_name(e.verification)).kv("note", e.note)
                .kv("type", type_ext(type_from_extension(e.name)));
            write_avail(w, qv);
            write_extents(w, e.extents, voff);
            w.end_object();
            on_item(user, w.str().c_str());
        }
        ++emitted;
    }
    JsonWriter s;
    s.begin_object().kv("fs", fs_name(k)).kv("cluster_size", sc->result.cluster_size)
        .kv("total_clusters", sc->result.total_clusters).kv("label", sc->result.label)
        .kv("entries", uint64_t(sc->result.entries.size())).kv("deleted", deleted).kv("emitted", emitted)
        .kv("cancelled", sc->result.cancelled);
    s.key("warnings").begin_array();
    for (auto& x : sc->result.warnings) s.value(x);
    s.end_array().end_object();
    if (out_summary) *out_summary = dup(s.str());
    bool cancelled = sc->result.cancelled;
    *out_scan = sc.release();
    return cancelled ? ARSH_E_CANCELLED : ARSH_OK;
    GUARD_END(out_summary)
}

ARSH_API void ARSH_CALL arsh_scan_free(arsh_scan* s) { delete s; }

ARSH_API int ARSH_CALL arsh_fs_verify(arsh_scan* s, uint64_t index, int deep, char** out_json) {
    if (!s || index >= s->result.entries.size()) return fail(out_json, ARSH_E_INVALID_ARG, "invalid entry");
    GUARD_BEGIN
    VerifyResult v = verify_entry(*s->volume, s->result.entries[size_t(index)], deep != 0);
    s->result.entries[size_t(index)].verification = v.verdict;
    JsonWriter w;
    w.begin_object().kv("verification", verification_name(v.verdict))
        .kv("note", v.note).kv("detected", type_ext(v.detected));
    write_avail(w, v);
    w.end_object();
    if (out_json) *out_json = dup(w.str());
    return ARSH_OK;
    GUARD_END(out_json)
}

ARSH_API int ARSH_CALL arsh_fs_read(arsh_scan* s, uint64_t index, uint64_t offset, void* buf, uint32_t len, uint32_t* out_read) {
    if (!s || !buf || index >= s->result.entries.size() || len > (16u << 20)) return ARSH_E_INVALID_ARG;
    if (out_read) *out_read = 0;
    try {
        const FsEntry& e = s->result.entries[size_t(index)];
        if (e.is_dir || offset >= e.size) return ARSH_OK;
        uint32_t n = uint32_t(std::min<uint64_t>(len, e.size - offset));
        ExtentSource src(*s->volume, e);
        src.set_tolerant(true);
        if (!src.read(offset, buf, n)) return src.device_gone() ? ARSH_E_DEVICE_REMOVED : ARSH_E_IO;
        if (out_read) *out_read = n;
        return ARSH_OK;
    } catch (...) {
        return ARSH_E_INTERNAL;
    }
}

static int check_dest(arsh_source* src, const std::string& dest, char** out_json) {
    std::string detail;
    DestCheck c = check_destination(src->dev->path(), src->dev->is_physical_disk(), src->dev->physical_disk_number(), dest, &detail);
    if (c == DestCheck::SameDisk)
        return fail(out_json, ARSH_E_SAME_DISK, "destination is on the same physical disk as the source; choose another drive");
    if (c == DestCheck::NotFound) return fail(out_json, ARSH_E_INVALID_ARG, "destination folder does not exist");
    if (c == DestCheck::Unknown && src->dev->is_physical_disk())
        return fail(out_json, ARSH_E_SAME_DISK, "could not prove the destination is on a different disk; choose another drive");
    return ARSH_OK;
}

static void write_recover_json(const RecoverResult& r, char** out_json) {
    JsonWriter w;
    w.begin_object().kv("ok", r.ok).kv("error", r.error).kv("path", r.output_path).kv("bytes", r.bytes_written)
        .kv("unreadable_bytes", r.unreadable_bytes).kv("sha256", r.sha256).kv("hash_verified", r.hash_verified)
        .kv("verification", verification_name(r.verdict)).kv("note", r.note)
        .kv("status", recovery_status_name(r.status)).kv("zero_bytes", r.zero_bytes).end_object();
    if (out_json) *out_json = dup(w.str());
}

ARSH_API int ARSH_CALL arsh_fs_recover(arsh_scan* s, uint64_t index, const char* dest_dir, const char* file_name,
                                       arsh_progress_cb progress, void* user, char** out_json) {
    if (!s || !dest_dir || index >= s->result.entries.size()) return fail(out_json, ARSH_E_INVALID_ARG, "invalid argument");
    GUARD_BEGIN
    arsh_source tmp{s->source, false};
    if (int c = check_dest(&tmp, dest_dir, out_json)) return c;
    const FsEntry& e = s->result.entries[size_t(index)];
    std::string name = file_name && *file_name ? file_name : e.name;
    RecoverResult r = recover_entry(*s->volume, e, dest_dir, name, wrap(progress, user));
    write_recover_json(r, out_json);
    if (r.ok) return ARSH_OK;
    if (r.error == "cancelled") return ARSH_E_CANCELLED;
    if (r.error.find("removed") != std::string::npos) return ARSH_E_DEVICE_REMOVED;
    return ARSH_E_IO;
    GUARD_END(out_json)
}

ARSH_API int ARSH_CALL arsh_carve(arsh_source* src, const char* options_json, arsh_progress_cb progress, arsh_item_cb on_item,
                                  void* user, char** out_summary) {
    if (!src) return fail(out_summary, ARSH_E_INVALID_ARG, "invalid argument");
    GUARD_BEGIN
    CarveOptions o;
    std::map<std::string, std::string> kv;
    if (options_json && *options_json && !parse_flat_json(options_json, kv)) return fail(out_summary, ARSH_E_INVALID_ARG, "bad options JSON");
    auto num = [&](const char* k, uint64_t d) { auto it = kv.find(k); return it == kv.end() ? d : std::stoull(it->second); };
    o.start = num("start", 0);
    uint64_t end = num("end", 0);
    o.end = end ? end : UINT64_MAX;
    o.alignment = uint32_t(std::clamp<uint64_t>(num("alignment", 512), 512, 1u << 20));
    if (!is_power_of_two(o.alignment)) return fail(out_summary, ARSH_E_INVALID_ARG, "alignment must be a power of two");
    o.include_text = kv.count("text") && kv["text"] == "true";
    if (kv.count("types")) {
        std::stringstream ss(kv["types"]);
        std::string t;
        while (std::getline(ss, t, ',')) {
            FileType ft = type_from_ext_token(t);
            if (ft == FileType::TXT) o.include_text = true;
            else if (ft != FileType::Unknown) o.types.insert(ft);
        }
    }
    if (o.start >= src->dev->size()) return fail(out_summary, ARSH_E_INVALID_ARG, "start offset beyond source");
    auto found = [&](const CarvedFile& c) {
        if (!on_item) return;
        int conf = 0;
        std::string basis;
        RecoveryStatus cst = classify_carved(c.validation.verdict, c.validation.fragmented, c.validation.size_estimated, c.type, &conf, &basis);
        JsonWriter w;
        w.begin_object().kv("id", c.id).kv("type", type_ext(c.type)).kv("label", type_label(c.type))
            .kv("status", recovery_status_name(cst)).kv("status_confidence", conf).kv("basis", basis)
            .kv("offset", c.offset).kv("length", c.length).kv("verification", verification_name(c.validation.verdict))
            .kv("confidence", c.validation.confidence).kv("fragmented", c.validation.fragmented)
            .kv("size_estimated", c.validation.size_estimated).kv("note", c.validation.note).kv("sha256", c.sha256)
            .kv("duplicate_of", c.duplicate_of).end_object();
        on_item(user, w.str().c_str());
    };
    CarveStats st = carve(*src->dev, o, wrap(progress, user), found);
    JsonWriter s;
    s.begin_object().kv("found", st.found).kv("bytes_scanned", st.bytes_scanned).kv("next_offset", st.next_offset)
        .kv("unreadable_sectors", st.unreadable_sectors).kv("cancelled", st.cancelled).end_object();
    if (out_summary) *out_summary = dup(s.str());
    return st.cancelled ? ARSH_E_CANCELLED : ARSH_OK;
    GUARD_END(out_summary)
}

ARSH_API int ARSH_CALL arsh_carve_recover(arsh_source* src, uint64_t offset, uint64_t length, const char* type_ext_s,
                                          const char* dest_dir, const char* file_name, arsh_progress_cb progress, void* user,
                                          char** out_json) {
    if (!src || !dest_dir || !file_name || length == 0) return fail(out_json, ARSH_E_INVALID_ARG, "invalid argument");
    GUARD_BEGIN
    if (!range_within(offset, length, src->dev->size())) return fail(out_json, ARSH_E_INVALID_ARG, "range outside source");
    if (int c = check_dest(src, dest_dir, out_json)) return c;
    RecoverResult r = recover_range(*src->dev, offset, length, type_from_ext_token(type_ext_s ? type_ext_s : ""), dest_dir,
                                    file_name, wrap(progress, user));
    write_recover_json(r, out_json);
    if (r.ok) return ARSH_OK;
    if (r.error == "cancelled") return ARSH_E_CANCELLED;
    if (r.error.find("removed") != std::string::npos) return ARSH_E_DEVICE_REMOVED;
    return ARSH_E_IO;
    GUARD_END(out_json)
}

ARSH_API int ARSH_CALL arsh_check_destination(arsh_source* src, const char* dest_dir, char** out_json) {
    if (!src || !dest_dir) return fail(out_json, ARSH_E_INVALID_ARG, "invalid argument");
    GUARD_BEGIN
    int c = check_dest(src, dest_dir, out_json);
    if (c == ARSH_OK && out_json) {
        JsonWriter w;
        w.begin_object().kv("code", 0).kv("ok", true).end_object();
        *out_json = dup(w.str());
    }
    return c;
    GUARD_END(out_json)
}

ARSH_API int ARSH_CALL arsh_image_create(arsh_source* src, const char* image_path, const char* options_json,
                                         arsh_progress_cb progress, void* user, char** out_json) {
    if (!src || !image_path) return fail(out_json, ARSH_E_INVALID_ARG, "invalid argument");
    GUARD_BEGIN
    std::map<std::string, std::string> kv;
    if (options_json && *options_json && !parse_flat_json(options_json, kv)) return fail(out_json, ARSH_E_INVALID_ARG, "bad options JSON");
    ImageOptions o;
    if (kv.count("block_size")) o.block_size = uint32_t(std::clamp<uint64_t>(std::stoull(kv["block_size"]), 512, 64u << 20));
    if (kv.count("retries")) o.retries = uint32_t(std::min<uint64_t>(std::stoull(kv["retries"]), 16));
    if (kv.count("resume")) o.resume = kv["resume"] == "true";
    std::string img = image_path;
    std::string dir = img.substr(0, img.find_last_of("/\\") == std::string::npos ? 0 : img.find_last_of("/\\"));
    if (!dir.empty()) {
        if (dir.size() == 2 && dir[1] == ':') dir += '\\';
        if (int c = check_dest(src, dir, out_json)) return c;
    }
    ImageResult r = create_image(*src->dev, img, o, wrap(progress, user));
    static const char* st[] = {"completed", "paused", "device_removed", "failed"};
    JsonWriter w;
    w.begin_object().kv("status", st[int(r.status)]).kv("error", r.error).kv("bytes_done", r.bytes_done).kv("total", r.total)
        .kv("bad_bytes", r.bad_bytes).kv("sha256", r.sha256).kv("map", r.map_path).kv("log", r.log_path);
    w.key("bad_ranges").begin_array();
    size_t n = 0;
    for (auto& b : r.bad_ranges) { if (++n > 1000) break; w.begin_object().kv("offset", b.offset).kv("length", b.length).end_object(); }
    w.end_array().end_object();
    if (out_json) *out_json = dup(w.str());
    switch (r.status) {
    case ImageStatus::Completed: return ARSH_OK;
    case ImageStatus::Paused: return ARSH_E_CANCELLED;
    case ImageStatus::DeviceRemoved: return ARSH_E_DEVICE_REMOVED;
    default: return r.error.find("exists") != std::string::npos ? ARSH_E_EXISTS : ARSH_E_IO;
    }
    GUARD_END(out_json)
}

ARSH_API int ARSH_CALL arsh_image_verify(const char* image_path, arsh_progress_cb progress, void* user, char** out_json) {
    if (!image_path) return fail(out_json, ARSH_E_INVALID_ARG, "invalid argument");
    GUARD_BEGIN
    ImageVerify v = verify_image(image_path, wrap(progress, user));
    JsonWriter w;
    w.begin_object().kv("ok", v.ok).kv("computed", v.computed).kv("expected", v.expected).kv("error", v.error).end_object();
    if (out_json) *out_json = dup(w.str());
    if (v.error == "cancelled") return ARSH_E_CANCELLED;
    return v.ok ? ARSH_OK : ARSH_E_IO;
    GUARD_END(out_json)
}

ARSH_API int ARSH_CALL arsh_validate_file(const char* path, char** out_json) {
    if (!path) return fail(out_json, ARSH_E_INVALID_ARG, "invalid argument");
    GUARD_BEGIN
    FileSource fs(path);
    if (!fs.ok()) return fail(out_json, ARSH_E_IO, "cannot open file");
    Validation v = validate_file(type_from_extension(path), fs, fs.size());
    JsonWriter w;
    w.begin_object().kv("verification", verification_name(v.verdict)).kv("type", type_ext(v.type)).kv("length", v.length)
        .kv("confidence", v.confidence).kv("note", v.note).end_object();
    if (out_json) *out_json = dup(w.str());
    return ARSH_OK;
    GUARD_END(out_json)
}

} // extern "C"
