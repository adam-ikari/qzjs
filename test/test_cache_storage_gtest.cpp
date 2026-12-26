// test_cache_storage_gtest.cpp -- Cache API (mock_libuv)
// Cache.keys() must resolve to Request objects per WHATWG, not URL strings.
#include "test_host.h"

class CacheStorageTest : public ::testing::Test {
protected:
    HostCtx *h = nullptr;

    void SetUp() override {
        h = host_create();
        ASSERT_NE(nullptr, h);
    }
    void TearDown() override { host_destroy(h); }
};

/* Regression: keys() used to push the raw map key (a URL string). A string is
 * not a Request and has no .url, so the pre-fix value is "1:false:" and the
 * header assertion below fails. */
TEST_F(CacheStorageTest, CacheKeysReturnsRequests) {
    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _keys = null;\n"
        "caches.open('regress').then(function(c){\n"
        "  return c.put(new Request('https://x/a'), new Response('A'))\n"
        "    .then(function(){ return c.keys(); });\n"
        "}).then(function(ks){\n"
        "  _keys = JSON.stringify([ks.length, ks[0] instanceof Request, ks[0].url]);\n"
        "});\n"
        "0", &out));

    std::string got;
    ASSERT_TRUE(host_poll_until_value(h, "_keys", "https://x/a", &got)) << got;
    EXPECT_NE(std::string::npos, got.find("[1,true,")) << got;
}

/* WHATWG Cache.put step: a 206 (Partial Content) response must be rejected --
 * storing it would hand partial data to every later match(). */
TEST_F(CacheStorageTest, PutRejectsPartialResponse) {
    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _put = null;\n"
        "caches.open('p206').then(function(c){\n"
        "  return c.put(new Request('https://x/a'), new Response('x', { status: 206 }))\n"
        "    .then(function(){ _put = 'resolved'; }, function(e){ _put = e.name; });\n"
        "});\n"
        "0", &out));
    std::string got;
    ASSERT_TRUE(host_poll_until_value(h, "_put", "TypeError", &got)) << got;
}

/* WHATWG Cache.put step: a response whose Vary header contains '*' matches
 * nothing on read-back, so put must reject instead of storing it. */
TEST_F(CacheStorageTest, PutRejectsVaryStarResponse) {
    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _put = null;\n"
        "caches.open('pvary').then(function(c){\n"
        "  return c.put(new Request('https://x/a'), new Response('x', { headers: { Vary: '*' } }))\n"
        "    .then(function(){ _put = 'resolved'; }, function(e){ _put = e.name; });\n"
        "});\n"
        "0", &out));
    std::string got;
    ASSERT_TRUE(host_poll_until_value(h, "_put", "TypeError", &got)) << got;
}

/* WHATWG: only GET requests may be stored; the old code stored anything. */
TEST_F(CacheStorageTest, PutRejectsNonGetRequest) {
    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _put = null;\n"
        "caches.open('m').then(function(c){\n"
        "  return c.put(new Request('https://x/a', { method: 'POST' }), new Response('x'))\n"
        "    .then(function(){ _put = 'resolved'; }, function(e){ _put = e.name; });\n"
        "});\n"
        "0", &out));
    std::string got;
    ASSERT_TRUE(host_poll_until_value(h, "_put", "TypeError", &got)) << got;
}
