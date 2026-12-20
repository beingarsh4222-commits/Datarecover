// Exercises the exported C ABI exactly as the managed application uses it.
#include "arsh/arsh_engine.h"
#include "helpers.hpp"

using namespace th;

namespace {
struct Collector {
    std::vector<std::string> items;
    int progress_calls = 0;
    int cancel_after = -1;
};
int ARSH_CALL on_progress(void* u, uint64_t, uint64_t) {
    auto* c = static_cast<Collector*>(u);
    ++c->progress_calls;
    return c->cancel_after < 0 || c->progress_calls < c->cancel_after;
}
void ARSH_CALL on_item(void* u, const char* json) { static_cast<Collector*>(u)->items.push_back(json); }
std::string take(char* p) { std::string s = p ? p : ""; arsh_free(p); return s; }

std::string img_file(TempDir& d, const std::string& afx) {
    std::string p = d.file(afx + ".img");
    write_file(p, load_afx(afx));
    return p;
}
} // namespace

TEST(CApi, RawDiskRequiresConsent) {
    arsh_source* s = nullptr;
    char* err = nullptr;
#ifdef _WIN32
    const char* raw = "\\\\.\\PhysicalDrive0";
#else
    const char* raw = "/dev/null";
#endif
    EXPECT_EQ(arsh_open(raw, 0, &s, &err), ARSH_E_CONSENT_REQUIRED);
    EXPECT_EQ(s, nullptr);
    EXPECT_NE(take(err).find("consent"), std::string::npos);
}

TEST(CApi, MissingSourceReportsError) {
    arsh_source* s = nullptr;
    char* err = nullptr;
    EXPECT_LT(arsh_open("/definitely/not/here.img", 0, &s, &err), 0);
    EXPECT_FALSE(take(err).empty());
}

TEST(CApi, QuickScanVerifyAndRecoverThroughAbi) {
    TempDir d;
    std::string path = img_file(d, "mbr_disk.afx");
    arsh_source* s = nullptr;
    char* err = nullptr;
    ASSERT_EQ(arsh_open(path.c_str(), 0, &s, &err), ARSH_OK) << take(err);
    char* info = nullptr;
    ASSERT_EQ(arsh_source_info(s, &info), ARSH_OK);
    std::string is = take(info);
    EXPECT_NE(is.find("\"fs\":\"NTFS\""), std::string::npos) << is;
    Collector c;
    arsh_scan* scan = nullptr;
    char* summary = nullptr;
    ASSERT_EQ(arsh_fs_scan(s, 1048576, 0, ARSH_SCAN_QUICK_VERIFY, on_progress, on_item, &c, &scan, &summary), ARSH_OK);
    std::string sum = take(summary);
    EXPECT_NE(sum.find("\"fs\":\"NTFS\""), std::string::npos);
    EXPECT_GT(c.progress_calls, 0);
    uint64_t idx = UINT64_MAX;
    for (auto& j : c.items)
        if (j.find("Quarterly report.pdf") != std::string::npos && j.find("\"deleted\":true") != std::string::npos) {
            idx = std::stoull(j.substr(j.find("\"index\":") + 8));
            EXPECT_TRUE(j.find("\"verification\":\"HeaderValid\"") != std::string::npos ||
                        j.find("\"verification\":\"StructureValid\"") != std::string::npos) << j;
        }
    ASSERT_NE(idx, UINT64_MAX);
    char* v = nullptr;
    ASSERT_EQ(arsh_fs_verify(scan, idx, 1, &v), ARSH_OK);
    EXPECT_NE(take(v).find("StructureValid"), std::string::npos);
    uint8_t buf[8] = {};
    uint32_t got = 0;
    ASSERT_EQ(arsh_fs_read(scan, idx, 0, buf, 8, &got), ARSH_OK);
    EXPECT_EQ(got, 8u);
    EXPECT_EQ(std::memcmp(buf, "%PDF-", 5), 0);
    TempDir out;
    char* rj = nullptr;
    ASSERT_EQ(arsh_fs_recover(scan, idx, out.str().c_str(), nullptr, nullptr, nullptr, &rj), ARSH_OK);
    std::string rs = take(rj);
    EXPECT_NE(rs.find("\"hash_verified\":true"), std::string::npos) << rs;
    EXPECT_TRUE(std::filesystem::exists(out.p / "Quarterly report.pdf"));
    arsh_scan_free(scan);
    arsh_close(s);
}

TEST(CApi, DeepScanAndCarveRecoverThroughAbi) {
    TempDir d;
    std::string path = img_file(d, "carve.afx");
    arsh_source* s = nullptr;
    ASSERT_EQ(arsh_open(path.c_str(), 0, &s, nullptr), ARSH_OK);
    Collector c;
    char* summary = nullptr;
    ASSERT_EQ(arsh_carve(s, "{\"types\":\"png,pdf\"}", on_progress, on_item, &c, &summary), ARSH_OK);
    std::string sum = take(summary);
    ASSERT_FALSE(c.items.empty());
    std::string first = c.items[0];
    uint64_t off = std::stoull(first.substr(first.find("\"offset\":") + 9));
    uint64_t len = std::stoull(first.substr(first.find("\"length\":") + 9));
    TempDir out;
    char* rj = nullptr;
    ASSERT_EQ(arsh_carve_recover(s, off, len, "png", out.str().c_str(), "found.png", nullptr, nullptr, &rj), ARSH_OK);
    EXPECT_NE(take(rj).find("StructureValid"), std::string::npos);
    // Out-of-range request rejected.
    EXPECT_EQ(arsh_carve_recover(s, UINT64_MAX - 5, 100, "png", out.str().c_str(), "x.png", nullptr, nullptr, &rj), ARSH_E_INVALID_ARG);
    arsh_free(rj);
    arsh_close(s);
}

TEST(CApi, CancellationReturnsCancelled) {
    TempDir d;
    std::string path = img_file(d, "carve.afx");
    arsh_source* s = nullptr;
    ASSERT_EQ(arsh_open(path.c_str(), 0, &s, nullptr), ARSH_OK);
    Collector c;
    c.cancel_after = 1;
    char* summary = nullptr;
    EXPECT_EQ(arsh_carve(s, "{}", on_progress, on_item, &c, &summary), ARSH_E_CANCELLED);
    EXPECT_NE(take(summary).find("\"cancelled\":true"), std::string::npos);
    arsh_close(s);
}

TEST(CApi, ImagingAndVerifyThroughAbi) {
    TempDir d;
    std::string path = img_file(d, "exfat.afx");
    arsh_source* s = nullptr;
    ASSERT_EQ(arsh_open(path.c_str(), 0, &s, nullptr), ARSH_OK);
    TempDir out;
    std::string ip = out.file("copy.img");
    char* j = nullptr;
    ASSERT_EQ(arsh_image_create(s, ip.c_str(), "{\"block_size\":65536}", nullptr, nullptr, &j), ARSH_OK);
    std::string js = take(j);
    EXPECT_NE(js.find("\"status\":\"completed\""), std::string::npos) << js;
    ASSERT_EQ(arsh_image_verify(ip.c_str(), nullptr, nullptr, &j), ARSH_OK);
    EXPECT_NE(take(j).find("\"ok\":true"), std::string::npos);
    ASSERT_EQ(arsh_image_create(s, ip.c_str(), "{\"resume\":false}", nullptr, nullptr, &j), ARSH_E_EXISTS);
    arsh_free(j);
    arsh_close(s);
}

TEST(CApi, BadArgumentsRejected) {
    char* j = nullptr;
    EXPECT_EQ(arsh_open(nullptr, 0, nullptr, &j), ARSH_E_INVALID_ARG);
    arsh_free(j);
    EXPECT_EQ(arsh_fs_verify(nullptr, 0, 0, &j), ARSH_E_INVALID_ARG);
    arsh_free(j);
    EXPECT_EQ(arsh_carve(nullptr, "{}", nullptr, nullptr, nullptr, &j), ARSH_E_INVALID_ARG);
    arsh_free(j);
    TempDir d;
    std::string path = img_file(d, "exfat.afx");
    arsh_source* s = nullptr;
    ASSERT_EQ(arsh_open(path.c_str(), 0, &s, nullptr), ARSH_OK);
    EXPECT_EQ(arsh_carve(s, "{not json", nullptr, nullptr, nullptr, &j), ARSH_E_INVALID_ARG);
    arsh_free(j);
    uint8_t b[4];
    EXPECT_EQ(arsh_read(s, UINT64_MAX, b, 4, nullptr), ARSH_E_INVALID_ARG);
    EXPECT_EQ(arsh_read(s, 0, b, 64u << 20, nullptr), ARSH_E_INVALID_ARG);
    arsh_close(s);
}

TEST(CApi, ListDisksReturnsJsonArray) {
    char* j = nullptr;
    ASSERT_EQ(arsh_list_disks(&j), ARSH_OK);
    std::string s = take(j);
    ASSERT_FALSE(s.empty());
    EXPECT_EQ(s.front(), '[');
    EXPECT_EQ(s.back(), ']');
}
