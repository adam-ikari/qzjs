// test_http_inflight_teardown_gtest.cpp -- regression for destroying with a non-streaming HTTP request in flight
//
// Background: c1425f9 "qz_destroy crashes with an in-flight request" only covered the streaming half.
// The non-streaming path (uv_io_http_request, i.e. the polyfill fetch fallback when streaming is
// unavailable) previously:
//   1. did not register itself in rt->http_ops and did not set rt->active_stream;
//   2. teardown's guard was `if (rt->active_stream)`, so uv_io_http_abort was never
//      called at all;
//   3. so op->cb(bridge_io_done) never fired -> qz_free_cb_data never ran ->
//      the two JSValues held by alloc_cb_data (promise resolve/reject) leaked ->
//      JS_FreeRuntime asserted on a non-empty gc_obj_list
//      `list_empty(&rt->gc_obj_list)' failed。
//
// The assertion is simply "does not crash". The accompanying DestroyAfterCompletedRequestBaseline is essential:
// if the control group (destroy after the request completes normally) also crashes, the problem is in the harness, not the in-flight path,
// and this file would not be testing what it claims.

#include "test_host.h"
#include "mock_libuv.h"
#include <cstring>
#include <string>

namespace {

/* Issue a request. url_resp is a pre-registered canned response; nullptr leaves the request stuck
   in-flight (no peer data at all). */
static void launch_http(HostCtx *h, const char *url) {
    std::string code = std::string("var _r=null;\n"
                                   "__native__.httpRequest('") + url +
                        "','GET','{}',null)\n"
                        "  .then(function(d){_r=d;})"
                        "  .catch(function(e){_r='error';});0";
    std::string out;
    host_eval(h, code.c_str(), &out);
}

}  // namespace

class InflightTeardownTest : public ::testing::Test {
protected:
    HostCtx *h = nullptr;
    void SetUp() override { h = host_create(); ASSERT_NE(nullptr, h); }
    /* The case destroys early and nulls it when needed; otherwise this is the fallback. */
    void TearDown() override { if (h) { host_destroy(h); h = nullptr; } }
};

TEST_F(InflightTeardownTest, DestroyWithInflightPlainRequestDoesNotCrash) {
    /* No pre-registered response -> the request stays in-flight. */
    launch_http(h, "http://example.test/hang");
    for (int i = 0; i < 30; i++) host_poll_sleep();

    host_destroy(h);
    h = nullptr;
    SUCCEED() << "destroy with in-flight plain request survived";
}

TEST_F(InflightTeardownTest, DestroyWithInflightTlsRequestDoesNotCrash) {
    launch_http(h, "https://example.test/hang");
    for (int i = 0; i < 30; i++) host_poll_sleep();

    host_destroy(h);
    h = nullptr;
    SUCCEED() << "destroy with in-flight TLS request survived";
}

TEST_F(InflightTeardownTest, DestroyAfterCompletedRequestBaseline) {
    const char *resp =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/plain\r\n"
        "Content-Length: 5\r\n"
        "\r\n"
        "hello";
    ASSERT_EQ(0, mock_tcp_respond(&h->rt->loop, resp, strlen(resp)));

    launch_http(h, "http://example.test/done");
    std::string v;
    ASSERT_TRUE(host_poll_until_value(h, "_r", "\"status\":200", &v))
        << "baseline: the request did not complete normally, later assertions are meaningless";

    host_destroy(h);
    h = nullptr;
    SUCCEED() << "baseline: destroy after completed request survived";
}