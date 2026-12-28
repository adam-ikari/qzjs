// test_crypto_random_gtest.cpp -- crypto.getRandomValues typed-array guard
#include "test_host.h"

class CryptoRandomTest : public ::testing::Test {
protected:
    HostCtx *h = nullptr;

    void SetUp() override {
        h = host_create();
        ASSERT_NE(nullptr, h);
    }
    void TearDown() override { host_destroy(h); }
};

/* WebCrypto allows every integer TypedArray view, including Uint8ClampedArray
 * and the BigInt variants; the guard used to reject them with a TypeError. */
TEST_F(CryptoRandomTest, AcceptsIntegerTypedArrays) {
    std::string v;
    ASSERT_TRUE(host_value(h,
        "(function(){\n"
        "  var out = [];\n"
        "  function probe(label, C) {\n"
        "    try { var a = new C(8); crypto.getRandomValues(a); out.push(label + ':ok'); }\n"
        "    catch (e) { out.push(label + ':' + e.name); }\n"
        "  }\n"
        "  probe('u8c', Uint8ClampedArray);\n"
        "  probe('i64', BigInt64Array);\n"
        "  probe('u64', BigUint64Array);\n"
        "  return JSON.stringify(out);\n"
        "})()", &v));
    EXPECT_NE(std::string::npos, v.find("u8c:ok")) << v;
    EXPECT_NE(std::string::npos, v.find("i64:ok")) << v;
    EXPECT_NE(std::string::npos, v.find("u64:ok")) << v;
}

TEST_F(CryptoRandomTest, RejectsFloatArrays) {
    std::string v;
    ASSERT_TRUE(host_value(h,
        "(function(){ try { crypto.getRandomValues(new Float32Array(4)); return 'no-throw'; }\n"
        " catch (e) { return e.name; } })()", &v));
    EXPECT_NE(std::string::npos, v.find("TypeError")) << v;
}
