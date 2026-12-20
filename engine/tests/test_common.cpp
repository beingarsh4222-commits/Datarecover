#include "common/bytes.hpp"
#include "common/checked.hpp"
#include "common/crc32.hpp"
#include "common/json.hpp"
#include "common/sha256.hpp"
#include <gtest/gtest.h>

using namespace arsh;

TEST(Sha256, KnownVectors) {
    EXPECT_EQ(Sha256::hash_hex("", 0), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    EXPECT_EQ(Sha256::hash_hex("abc", 3), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    std::string m(1000000, 'a');
    EXPECT_EQ(Sha256::hash_hex(m.data(), m.size()), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST(Sha256, StateCheckpointResumesIdentically) {
    std::vector<uint8_t> d(100003);
    for (size_t i = 0; i < d.size(); ++i) d[i] = uint8_t(i * 31 + 7);
    Sha256 a;
    a.update(d.data(), 777);
    Sha256::State st = a.state();
    Sha256 b;
    b.restore(st);
    b.update(d.data() + 777, d.size() - 777);
    EXPECT_EQ(b.finish_hex(), Sha256::hash_hex(d.data(), d.size()));
}

TEST(Crc32, KnownVector) { EXPECT_EQ(crc32("123456789", 9), 0xCBF43926u); }

TEST(Checked, OverflowDetected) {
    EXPECT_THROW(checked_add(UINT64_MAX, 1), ParseError);
    EXPECT_THROW(checked_mul(UINT64_MAX / 2 + 1, 2), ParseError);
    EXPECT_EQ(checked_mul(4096, 1000), 4096000u);
    EXPECT_FALSE(range_within(UINT64_MAX - 10, 20, UINT64_MAX));
    EXPECT_TRUE(range_within(10, 10, 20));
    EXPECT_FALSE(range_within(10, 11, 20));
}

TEST(ByteView, BoundsChecked) {
    uint8_t b[4] = {1, 2, 3, 4};
    ByteView v(b, 4);
    EXPECT_EQ(v.u32le(0), 0x04030201u);
    EXPECT_THROW(v.u32le(1), ParseError);
    EXPECT_THROW(v.u8(4), ParseError);
    EXPECT_EQ(v.sleN(2, 2), int64_t(0x0403));
    uint8_t n[2] = {0xFF, 0xFF};
    EXPECT_EQ(ByteView(n, 2).sleN(0, 2), -1);
}

TEST(Utf16, SurrogatesAndInvalid) {
    const uint8_t s[] = {'A', 0, 0x3D, 0xD8, 0x00, 0xDE, 0x00, 0xD8};  // A, U+1F600, lone high surrogate
    std::string u = utf16le_to_utf8(s, 4);
    EXPECT_EQ(u, std::string("A\xF0\x9F\x98\x80\xEF\xBF\xBD"));
}

TEST(FileName, Sanitized) {
    EXPECT_EQ(sanitize_file_name("a:b*c?.txt"), "a_b_c_.txt");
    EXPECT_EQ(sanitize_file_name("name. "), "name");
    EXPECT_EQ(sanitize_file_name(""), "_");
}

TEST(Json, WriterAndFlatParser) {
    JsonWriter w;
    w.begin_object().kv("a", 1).kv("s", std::string("q\"\\\n")).key("arr").begin_array().value(1).value(2).end_array().kv("b", true).end_object();
    EXPECT_EQ(w.str(), "{\"a\":1,\"s\":\"q\\\"\\\\\\n\",\"arr\":[1,2],\"b\":true}");
    std::map<std::string, std::string> m;
    ASSERT_TRUE(parse_flat_json("{\"start\": 512, \"types\":\"jpg,png\", \"text\":true}", m));
    EXPECT_EQ(m["start"], "512");
    EXPECT_EQ(m["types"], "jpg,png");
    EXPECT_EQ(m["text"], "true");
    EXPECT_FALSE(parse_flat_json("{\"a\":", m));
    EXPECT_FALSE(parse_flat_json("not json", m));
}
