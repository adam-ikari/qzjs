// test_fetch_stream_gtest.cpp -- fetch streaming path (execution model A / mock_libuv)
// fetch internally goes through pal.httpRequestStream: onHeaders resolves the fetch promise (a Response
// with a ReadableStream body), onData enqueues, onEnd(0) closes the stream -> resp.text() completes.
#include "test_host.h"
#include <cstring>

class FetchStreamTest : public ::testing::Test {
protected:
    HostCtx *h = nullptr;

    void SetUp() override {
        h = host_create();
        ASSERT_NE(nullptr, h);
    }
    void TearDown() override { host_destroy(h); }
};

TEST_F(FetchStreamTest, ResponseHasReadableStreamBody) {
    const char *resp =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: 11\r\n"
        "\r\n"
        "{\"ok\":true}";
    ASSERT_EQ(0, mock_tcp_respond(&h->rt->loop, resp, strlen(resp)));

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _result = null;\n"
        "fetch('http://test.local/data').then(function(resp){\n"
        "  _result = JSON.stringify({\n"
        "    status: resp.status,\n"
        "    hasBody: resp.body !== null,\n"
        "    hasReader: (resp.body && typeof resp.body.getReader === 'function')\n"
        "  });\n"
        "}).catch(function(e){ _result = 'error:' + e.message; });\n"
        "0", &out));

    std::string v;
    ASSERT_TRUE(host_poll_until_value(h, "_result", "\"hasReader\":true", &v, 30000));
    EXPECT_NE(std::string::npos, v.find("\"status\":200"));
    EXPECT_NE(std::string::npos, v.find("\"hasBody\":true"));
}

TEST_F(FetchStreamTest, TextReadsFullStreamingBody) {
    const char *resp =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/plain\r\n"
        "Content-Length: 20\r\n"
        "\r\n"
        "polyfill fetch works";
    ASSERT_EQ(0, mock_tcp_respond(&h->rt->loop, resp, strlen(resp)));

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _text_result = null;\n"
        "fetch('http://test.local/hello').then(function(resp){\n"
        "  return resp.text();\n"
        "}).then(function(t){\n"
        "  _text_result = t;\n"
        "}).catch(function(e){ _text_result = 'error:' + e.message; });\n"
        "0", &out));

    std::string v;
    ASSERT_TRUE(host_poll_until_value(h, "_text_result", "polyfill fetch works", &v, 30000));
}

// ================================================================
// fetch redirect semantics (redirect:'error' / 'manual' / 'follow')
// ================================================================

TEST_F(FetchStreamTest, RedirectErrorRejects) {
    /* redirect:'error': a 3xx must reject, never return a response */
    const char *resp =
        "HTTP/1.1 302 Found\r\n"
        "Location: http://test.local/other\r\n"
        "Content-Length: 0\r\n"
        "\r\n";
    ASSERT_EQ(0, mock_tcp_respond(&h->rt->loop, resp, strlen(resp)));

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _redirect_err = null;\n"
        "fetch('http://test.local/a', {redirect:'error'})\n"
        "  .then(function(){ _redirect_err = 'resolved'; })\n"
        "  .catch(function(e){ _redirect_err = 'rejected:' + e.name; });\n"
        "0", &out));

    std::string v;
    ASSERT_TRUE(host_poll_until_value(h, "_redirect_err", "rejected", &v, 30000));
    /* must not resolve */
    EXPECT_NE(std::string::npos, v.find("rejected")) << "got: " << v;
}

TEST_F(FetchStreamTest, RedirectManualStatusZero) {
    /* redirect:'manual': returns an empty Response with status=0 (opaqueredirect), no following */
    const char *resp =
        "HTTP/1.1 302 Found\r\n"
        "Location: http://test.local/other\r\n"
        "Content-Length: 0\r\n"
        "\r\n";
    ASSERT_EQ(0, mock_tcp_respond(&h->rt->loop, resp, strlen(resp)));

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _manual = null;\n"
        "fetch('http://test.local/a', {redirect:'manual'})\n"
        "  .then(function(r){ _manual = JSON.stringify({s: r.status, t: r.type}); })\n"
        "  .catch(function(e){ _manual = 'error:' + e.message; });\n"
        "0", &out));

    std::string v;
    ASSERT_TRUE(host_poll_until_value(h, "_manual", "\"s\":0", &v, 30000));
    EXPECT_NE(std::string::npos, v.find("\"t\":\"opaqueredirect\"")) << "got: " << v;
}

TEST_F(FetchStreamTest, RedirectFollow) {
    /* redirect:'follow' (default): follows Location and re-requests, finally getting the 200 body */
    const char *resp302 =
        "HTTP/1.1 302 Found\r\n"
        "Location: http://test.local/final\r\n"
        "Content-Length: 0\r\n"
        "\r\n";
    const char *resp200 =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/plain\r\n"
        "Content-Length: 13\r\n"
        "\r\n"
        "followed body";
    ASSERT_EQ(0, mock_tcp_respond(&h->rt->loop, resp302, strlen(resp302)));
    ASSERT_EQ(0, mock_tcp_respond(&h->rt->loop, resp200, strlen(resp200)));

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _followed = null;\n"
        "fetch('http://test.local/a')\n"
        "  .then(function(r){ return r.text(); })\n"
        "  .then(function(t){ _followed = t; })\n"
        "  .catch(function(e){ _followed = 'error:' + e.message; });\n"
        "0", &out));

    std::string v;
    ASSERT_TRUE(host_poll_until_value(h, "_followed", "followed body", &v, 30000));
}

// ================================================================
// fetch request body (serializeBody + whenBodyReady chain):
// the body is uniformly serialized to bytes (Uint8Array) and passed to pal.httpRequestStream;
// for a stream body the request is sent only after the async read completes.
// ================================================================

TEST_F(FetchStreamTest, PostStringBody) {
    const char *resp =
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 2\r\n"
        "\r\n"
        "ok";
    ASSERT_EQ(0, mock_tcp_respond(&h->rt->loop, resp, strlen(resp)));

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _post = null;\n"
        "fetch('http://test.local/post', {method:'POST', body:'hello'})\n"
        "  .then(function(r){ return r.text(); })\n"
        "  .then(function(t){ _post = t; })\n"
        "  .catch(function(e){ _post = 'error:' + e.message; });\n"
        "0", &out));

    std::string v;
    ASSERT_TRUE(host_poll_until_value(h, "_post", "ok", &v, 30000));
}

TEST_F(FetchStreamTest, PostUint8ArrayBody) {
    const char *resp =
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 2\r\n"
        "\r\n"
        "ok";
    ASSERT_EQ(0, mock_tcp_respond(&h->rt->loop, resp, strlen(resp)));

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _post = null;\n"
        "var _bytes = new Uint8Array([104, 105]);  /* 'hi' as raw bytes */\n"
        "fetch('http://test.local/post', {method:'POST', body:_bytes})\n"
        "  .then(function(r){ return r.text(); })\n"
        "  .then(function(t){ _post = t; })\n"
        "  .catch(function(e){ _post = 'error:' + e.message; });\n"
        "0", &out));

    std::string v;
    ASSERT_TRUE(host_poll_until_value(h, "_post", "ok", &v, 30000));
}

TEST_F(FetchStreamTest, PostReadableStreamBody) {
    /* stream body: serializeBody reads all chunks asynchronously before sending the request */
    const char *resp =
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 2\r\n"
        "\r\n"
        "ok";
    ASSERT_EQ(0, mock_tcp_respond(&h->rt->loop, resp, strlen(resp)));

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _post = null;\n"
        "var _stream = new ReadableStream({\n"
        "  start: function(c){ c.enqueue('chunk1'); c.enqueue('chunk2'); c.close(); }\n"
        "});\n"
        "fetch('http://test.local/post', {method:'POST', body:_stream})\n"
        "  .then(function(r){ return r.text(); })\n"
        "  .then(function(t){ _post = t; })\n"
        "  .catch(function(e){ _post = 'error:' + e.message; });\n"
        "0", &out));

    std::string v;
    ASSERT_TRUE(host_poll_until_value(h, "_post", "ok", &v, 30000));
}

TEST_F(FetchStreamTest, PostStreamErrorRejects) {
    /* stream read failure -> the reject branch of whenBodyReady */
    const char *resp =
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 2\r\n"
        "\r\n"
        "ok";
    ASSERT_EQ(0, mock_tcp_respond(&h->rt->loop, resp, strlen(resp)));

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _post = null;\n"
        "var _stream = new ReadableStream({\n"
        "  start: function(c){ c.error(new Error('boom')); }\n"
        "});\n"
        "fetch('http://test.local/post', {method:'POST', body:_stream})\n"
        "  .then(function(){ _post = 'resolved'; })\n"
        "  .catch(function(e){ _post = 'rejected:' + e.message; });\n"
        "0", &out));

    std::string v;
    ASSERT_TRUE(host_poll_until_value(h, "_post", "rejected", &v, 30000));
}

// Incoming request bodies are streams: consuming them must read the stream,
// not stringify it ("[object Object]"). A Node Readable passed by a compat
// layer has no getReader, only Symbol.asyncIterator.
TEST_F(FetchStreamTest, RequestTextConsumesStreamBody) {
    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _req_text = null;\n"
        "var _rs = new ReadableStream({\n"
        "  start: function(c){ c.enqueue(new TextEncoder().encode('hel'));\n"
        "                       c.enqueue(new TextEncoder().encode('lo')); c.close(); }\n"
        "});\n"
        "new Request('http://x/', {method:'POST', body:_rs}).text()\n"
        "  .then(function(t){ _req_text = t; })\n"
        "  .catch(function(e){ _req_text = 'error:' + e.message; });\n"
        "0", &out));
    std::string v;
    ASSERT_TRUE(host_poll_until_value(h, "_req_text", "hello", &v, 30000));
}

TEST_F(FetchStreamTest, RequestJsonConsumesAsyncIterableBody) {
    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _req_json = null;\n"
        "function makeIt(){\n"
        "  var parts = [new TextEncoder().encode('{\"a\":'), '1}'];\n"
        "  var i = 0;\n"
        "  var it = {};\n"
        "  it[Symbol.asyncIterator] = function(){ return this; };\n"
        "  it.next = function(){ return i < parts.length\n"
        "    ? Promise.resolve({done:false, value:parts[i++]}) : Promise.resolve({done:true}); };\n"
        "  return it;\n"
        "}\n"
        "new Request('http://x/', {method:'POST', body:makeIt()}).json()\n"
        "  .then(function(j){ _req_json = 'a:' + j.a; })\n"
        "  .catch(function(e){ _req_json = 'error:' + e.message; });\n"
        "0", &out));
    std::string v;
    ASSERT_TRUE(host_poll_until_value(h, "_req_json", "a:1", &v, 30000));
}

// arrayBuffer used to go through text(), i.e. UTF-8 decode + encode, which
// corrupts binary bodies.
TEST_F(FetchStreamTest, RequestArrayBufferKeepsBytes) {
    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _req_ab = null;\n"
        "new Request('http://x/', {method:'POST', body:new Uint8Array([255, 0, 128])}).arrayBuffer()\n"
        "  .then(function(b){ _req_ab = Array.from(new Uint8Array(b)).join(','); })\n"
        "  .catch(function(e){ _req_ab = 'error:' + e.message; });\n"
        "0", &out));
    std::string v;
    ASSERT_TRUE(host_poll_until_value(h, "_req_ab", "255,0,128", &v, 30000));
}

// A byte Response body stays bytes: body/arrayBuffer used to go through
// consumeBody + stringToUint8Array (UTF-8 decode/encode), which replaced
// invalid sequences with U+FFFD and grew the payload.
TEST_F(FetchStreamTest, ResponseBodyKeepsBinaryBytes) {
    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _resp_bin = null;\n"
        "var _resp = new Response(new Uint8Array([255, 0, 128]));\n"
        "_resp.arrayBuffer().then(function(b){\n"
        "  _resp_bin = Array.from(new Uint8Array(b)).join(',');\n"
        "}).catch(function(e){ _resp_bin = 'error:' + e.message; });\n"
        "0", &out));
    std::string v;
    ASSERT_TRUE(host_poll_until_value(h, "_resp_bin", "255,0,128", &v, 30000));

    ASSERT_TRUE(host_eval(h,
        "var _resp_body = null;\n"
        "new Response(new Uint8Array([255, 0, 128])).body.getReader().read().then(function(r){\n"
        "  _resp_body = Array.from(r.value).join(',');\n"
        "}).catch(function(e){ _resp_body = 'error:' + e.message; });\n"
        "0", &out));
    ASSERT_TRUE(host_poll_until_value(h, "_resp_body", "255,0,128", &v, 30000));
}
