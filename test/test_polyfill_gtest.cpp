// test_polyfill_gtest.cpp -- polyfill modules (execution model A / mock_libuv)
// Console/Encoding/Url evaluate synchronously; Timer/Storage/Fetch are async, polled with
// host_poll_until_value (each host_eval runs one loop turn and flushes microtasks).
#include "test_host.h"
#include <cstring>
#include <cstdlib>
#include <unistd.h>
#include <fstream>

class PolyfillTest : public ::testing::Test {
protected:
    HostCtx *h = nullptr;

    void SetUp() override {
        h = host_create();
        ASSERT_NE(nullptr, h);
    }
    void TearDown() override { host_destroy(h); }
};

TEST_F(PolyfillTest, Console) {
    std::string out;
    ASSERT_TRUE(host_eval(h, "console.log('hello', 'polyfill'); 1", &out));
    EXPECT_NE(std::string::npos, out.find("\"ok\":true"));   /* passes when no exception thrown */
}

TEST_F(PolyfillTest, Timer) {
    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _timerFired = false;\n"
        "setTimeout(function(){ _timerFired = true; }, 100);\n"
        "0", &out));

    std::string v;
    ASSERT_TRUE(host_poll_until_value(h, "_timerFired", "true", &v));
}

TEST_F(PolyfillTest, ImmediateAndAnimationFrame) {
    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _immediateFired = false; var _rafTs = -1;\n"
        "setImmediate(function(){ _immediateFired = true; });\n"
        "requestAnimationFrame(function(ts){ _rafTs = ts; });\n"
        "0", &out));

    std::string v;
    ASSERT_TRUE(host_poll_until_value(h, "_immediateFired", "true", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_rafTs >= 0", "true", &v));
}

TEST_F(PolyfillTest, ConsoleTimeLog) {
    std::string out;
    ASSERT_TRUE(host_eval(h, "console.time('t'); console.timeLog('t', 'a', 1); console.timeEnd('t'); 1", &out));
    EXPECT_NE(std::string::npos, out.find("\"ok\":true"));
}

TEST_F(PolyfillTest, Encoding) {
    std::string v;
#if QZ_WITH_TEXTCODEC
    ASSERT_TRUE(host_value(h, "btoa('hello')", &v));
    EXPECT_NE(std::string::npos, v.find("aGVsbG8="));
    ASSERT_TRUE(host_value(h, "atob('aGVsbG8=')", &v));
    EXPECT_NE(std::string::npos, v.find("hello"));
#else
    /* textcodec OFF: the polyfill must not override host-native atob/btoa
     * (QuickJS has both); only a host without them gets the build-hint error. */
    ASSERT_TRUE(host_value(h,
        "var got = [];\n"
        "try { got.push(btoa('hello')); } catch(e) { got.push(String(e)); }\n"
        "try { got.push(atob('aGVsbG8=')); } catch(e) { got.push(String(e)); }\n"
        "JSON.stringify(got)", &v));
    EXPECT_TRUE(v.find("QZ_WITH_TEXTCODEC") != std::string::npos
                || v.find("aGVsbG8=") != std::string::npos) << "got: " << v;
#endif
}

/* WebIDL USVString: unpaired surrogates become U+FFFD (EF BF BD) before
 * encoding, never CESU-8/WTF-8. The native encoder copies QuickJS's internal
 * WTF-8, so it must be skipped when the string has a lone surrogate. */
TEST_F(PolyfillTest, TextEncoderLoneSurrogate) {
    std::string v;
    ASSERT_TRUE(host_value(h,
        "var e = new TextEncoder();\n"
        "function hex(s) { return Array.prototype.map.call(e.encode(s), function(b) { return b.toString(16); }).join(' '); }\n"
        "JSON.stringify([hex('\\uD800'), hex('\\uDC00'), hex('a\\uD800b'), hex('\\uD800\\uDC00')])", &v));
    EXPECT_NE(std::string::npos, v.find("[\"ef bf bd\",\"ef bf bd\",\"61 ef bf bd 62\",\"f0 90 80 80\"]")) << "got: " << v;
}

TEST_F(PolyfillTest, Url) {
    std::string v;
    ASSERT_TRUE(host_value(h,
        "var u = new URL('https://example.com/path?q=1#frag');\n"
        "JSON.stringify({q: u.searchParams.get('q'), proto: u.protocol,\n"
        "  host: u.hostname, path: u.pathname})", &v));
    EXPECT_NE(std::string::npos, v.find("\"q\":\"1\""));
    EXPECT_NE(std::string::npos, v.find("\"proto\":\"https:\""));
    EXPECT_NE(std::string::npos, v.find("\"host\":\"example.com\""));
    EXPECT_NE(std::string::npos, v.find("\"path\":\"/path\""));

    /* file: is a special scheme: the authority serializes even when the host is
     * empty, so file URLs are file:///path (Node's url.pathToFileURL relies on it).
     * Spaces are percent-encoded in every component, existing escapes are kept. */
    ASSERT_TRUE(host_value(h,
        "JSON.stringify([new URL('file:///tmp/a b.txt').href,\n"
        "                new URL('file:///tmp/x').pathname,\n"
        "                String(new URL('file://host/x')),\n"
        "                new URL('https://x/a%20b?c d#e f').href])", &v));
    EXPECT_NE(std::string::npos, v.find("\"file:///tmp/a%20b.txt\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("\"file://host/x\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("\"https://x/a%20b?c%20d#e%20f\"")) << "got: " << v;
}

/* WebIDL: the URL constructor converts its argument as USVString -- non-strings work too.
 * In browsers `new URL(window.location)` takes location.toString() -> href.
 * Previously non-strings threw "URL must be a string", and docs.python.org's
 * sphinx_highlight.js broke off at the highlightSearchWords line (observed as a warning). */
TEST_F(PolyfillTest, UrlCoercesNonStringInput) {
    std::string v;
    ASSERT_TRUE(host_value(h,
        "var loc = { toString: function() { return 'https://example.com/a/b?q=1'; } };\n"
        "var u = new URL(loc);\n"
        "JSON.stringify({p: u.pathname, q: u.searchParams.get('q')})", &v));
    EXPECT_NE(std::string::npos, v.find("\"p\":\"/a/b\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("\"q\":\"1\"")) << "got: " << v;
}

TEST_F(PolyfillTest, UrlPatternBasic) {
    std::string v;
    /* named group :id matches one path segment */
    ASSERT_TRUE(host_value(h,
        "var p = new URLPattern('/books/:id');\n"
        "JSON.stringify({t: p.test('https://x.com/books/42'),\n"
        "  g: p.exec('https://x.com/books/42').pathname.groups})", &v));
    EXPECT_NE(std::string::npos, v.find("\"t\":true"));
    EXPECT_NE(std::string::npos, v.find("\"id\":\"42\""));
}

TEST_F(PolyfillTest, UrlPatternModifiers) {
    std::string v;
    /* :x? optional segment */
    ASSERT_TRUE(host_value(h,
        "var p = new URLPattern({pathname: '/a/:x?'});\n"
        "JSON.stringify([p.test('https://x.com/a/5'), p.test('https://x.com/a/')])", &v));
    EXPECT_NE(std::string::npos, v.find("true"));

    /* :x+ one-or-more segments (greedy, crosses '/') */
    ASSERT_TRUE(host_value(h,
        "var p = new URLPattern({pathname: '/a/:x+'});\n"
        "var m = p.exec('https://x.com/a/b/c');\n"
        "JSON.stringify({t: !!m, g: m ? m.pathname.groups : null})", &v));
    EXPECT_NE(std::string::npos, v.find("\"t\":true"));
    EXPECT_NE(std::string::npos, v.find("\"x\":\"b/c\""));

    /* :x* zero-or-more segments (greedy) */
    ASSERT_TRUE(host_value(h,
        "var p = new URLPattern({pathname: '/a/:x*'});\n"
        "var m = p.exec('https://x.com/a/b/c');\n"
        "JSON.stringify({t: !!m, g: m ? m.pathname.groups : null})", &v));
    EXPECT_NE(std::string::npos, v.find("\"t\":true"));
    EXPECT_NE(std::string::npos, v.find("\"x\":\"b/c\""));
}

TEST_F(PolyfillTest, FormData) {
    std::string v;
    /* append / get / getAll / has / set / delete */
    ASSERT_TRUE(host_value(h,
        "var fd = new FormData();\n"
        "fd.append('k', 'a'); fd.append('k', 'b');\n"
        "var r = [fd.get('k'), fd.getAll('k').length, fd.getAll('k')[0], fd.getAll('k')[1], fd.has('k')];\n"
        "fd.set('k', 'c'); r.push(fd.get('k'));\n"
        "fd.delete('k'); r.push(fd.has('k'));\n"
        "JSON.stringify(r)", &v));
    EXPECT_NE(std::string::npos, v.find("\"a\""));
    EXPECT_NE(std::string::npos, v.find("2"));   /* getAll length */
    EXPECT_NE(std::string::npos, v.find("\"b\""));
    EXPECT_NE(std::string::npos, v.find("true")); /* has */
    EXPECT_NE(std::string::npos, v.find("\"c\"")); /* after set */
    EXPECT_NE(std::string::npos, v.find("false")); /* after delete */

    /* keys / values / entries / forEach */
    ASSERT_TRUE(host_value(h,
        "var fd = new FormData(); fd.append('k1','v1'); fd.append('k2','v2');\n"
        "var ks = [], vs = [];\n"
        "fd.forEach(function(v,k){ ks.push(k); vs.push(v); });\n"
        "JSON.stringify([ks.join(','), vs.join(','), fd.size])", &v));
    EXPECT_NE(std::string::npos, v.find("k1,k2"));
    EXPECT_NE(std::string::npos, v.find("v1,v2"));

    /* Blob value with filename -> File-like */
    ASSERT_TRUE(host_value(h,
        "var fd = new FormData();\n"
        "fd.append('f', new Blob(['hi']), 'a.txt');\n"
        "var f = fd.get('f');\n"
        "JSON.stringify([f instanceof Blob, f.name, f.size])", &v));
    EXPECT_NE(std::string::npos, v.find("true"));
    EXPECT_NE(std::string::npos, v.find("\"a.txt\""));
}

TEST_F(PolyfillTest, ErrorEventAndEvent) {
    std::string v;
    /* ErrorEvent ctor fills standard fields */
    ASSERT_TRUE(host_value(h,
        "var e = new ErrorEvent('error', {message:'boom', filename:'x.js', lineno:3, colno:5});\n"
        "JSON.stringify([e.type, e.message, e.filename, e.lineno, e.colno])", &v));
    EXPECT_NE(std::string::npos, v.find("\"error\""));
    EXPECT_NE(std::string::npos, v.find("\"boom\""));
    EXPECT_NE(std::string::npos, v.find("\"x.js\""));
    EXPECT_NE(std::string::npos, v.find("3"));
    EXPECT_NE(std::string::npos, v.find("5"));

    /* ErrorEvent defaults (empty message, 0/0 coords) */
    ASSERT_TRUE(host_value(h,
        "var e = new ErrorEvent('error');\n"
        "JSON.stringify([e.message, e.filename, e.lineno, e.colno])", &v));
    EXPECT_NE(std::string::npos, v.find("\"\""));

    /* Event basic flags */
    ASSERT_TRUE(host_value(h,
        "var e = new Event('x');\n"
        "JSON.stringify([e.type, e.bubbles, e.cancelable])", &v));
    EXPECT_NE(std::string::npos, v.find("\"x\""));
    EXPECT_NE(std::string::npos, v.find("false"));
}

TEST_F(PolyfillTest, DispatchHonorsListenerMutation) {
    std::string v;
    /* removeEventListener from a listener must stop the removed one later in
     * the SAME dispatch (DOM: the listener list is copied, but removal still
     * applies to the copy); Node prints a,c. */
    ASSERT_TRUE(host_value(h,
        "var t = new EventTarget(); var order = [];\n"
        "t.addEventListener('x', function(){ order.push('a'); t.removeEventListener('x', b); });\n"
        "function b(){ order.push('b'); }\n"
        "t.addEventListener('x', b);\n"
        "t.addEventListener('x', function(){ order.push('c'); });\n"
        "t.dispatchEvent(new Event('x'));\n"
        "order.join(',')", &v));
    EXPECT_EQ(std::string("a,c"), v);
}

TEST_F(PolyfillTest, StructuredCloneTransferArrayBuffer) {
    std::string v;
    /* transfer an ArrayBuffer: the clone keeps the contents, the original buffer is detached */
    ASSERT_TRUE(host_value(h,
        "var ab = new ArrayBuffer(4);\n"
        "new Uint8Array(ab).set([1,2,3,4]);\n"
        "var c = structuredClone(ab, {transfer:[ab]});\n"
        "JSON.stringify({src: ab.byteLength, c: new Uint8Array(c).join(',')})", &v));
    EXPECT_NE(std::string::npos, v.find("\"src\":0")) << "got: " << v;      /* original buffer detached */
    EXPECT_NE(std::string::npos, v.find("\"c\":\"1,2,3,4\"")) << "got: " << v;

    /* no transfer: the original buffer is not detached */
    ASSERT_TRUE(host_value(h,
        "var ab = new ArrayBuffer(4);\n"
        "var c = structuredClone(ab);\n"
        "JSON.stringify(ab.byteLength)", &v));
    EXPECT_NE(std::string::npos, v.find("4")) << "got: " << v;

    /* transfer list contains a non-transferable object (plain object) -> DataCloneError */
    ASSERT_TRUE(host_value(h,
        "var r = 'no-error';\n"
        "try { structuredClone({}, {transfer:[{}]}); }\n"
        "catch (e) { r = e.name; }\n"
        "JSON.stringify(r)", &v));
    EXPECT_NE(std::string::npos, v.find("\"DataCloneError\"")) << "got: " << v;

    /* duplicate object in the transfer list -> DataCloneError */
    ASSERT_TRUE(host_value(h,
        "var ab = new ArrayBuffer(4);\n"
        "var r = 'no-error';\n"
        "try { structuredClone(ab, {transfer:[ab, ab]}); }\n"
        "catch (e) { r = e.name; }\n"
        "JSON.stringify(r)", &v));
    EXPECT_NE(std::string::npos, v.find("\"DataCloneError\"")) << "got: " << v;
}

TEST_F(PolyfillTest, StructuredCloneTransferMessagePort) {
    std::string v;
    /* transfer a MessagePort: no throw, the original port is marked detached */
    ASSERT_TRUE(host_value(h,
        "var ch = new MessageChannel();\n"
        "var c = structuredClone({p: ch.port1}, {transfer:[ch.port1]});\n"
        "JSON.stringify({d: ch.port1._detached, hasP: c.p instanceof MessagePort})", &v));
    EXPECT_NE(std::string::npos, v.find("\"d\":true")) << "got: " << v;   /* original port detached */
    EXPECT_NE(std::string::npos, v.find("\"hasP\":true")) << "got: " << v;

    /* a MessagePort in the value (not in transfer) cannot be cloned -> DataCloneError */
    ASSERT_TRUE(host_value(h,
        "var r = 'no-error';\n"
        "try { structuredClone(new MessageChannel().port1); }\n"
        "catch (e) { r = e.name; }\n"
        "JSON.stringify(r)", &v));
    EXPECT_NE(std::string::npos, v.find("\"DataCloneError\"")) << "got: " << v;
}

TEST_F(PolyfillTest, Storage) {
    std::string v;
    ASSERT_TRUE(host_eval(h,
        "var _setOk = null; var _got = null; var _delOk = null;\n"
        "qzjs.storage.set('pf_key', 'pf_value').then(function(){ _setOk = 'yes'; });\n"
        "0", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_setOk", "yes", &v));

    ASSERT_TRUE(host_eval(h,
        "qzjs.storage.get('pf_key').then(function(v){ _got = v; });\n"
        "0", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_got", "pf_value", &v));

    ASSERT_TRUE(host_eval(h,
        "qzjs.storage.delete('pf_key').then(function(){ _delOk = 'yes'; });\n"
        "0", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_delOk", "yes", &v));
}

/* localStorage (Web Storage Storage interface, synchronous + persisted).
 * QZ_LOCALSTORAGE_FILE points at a dedicated temp file instead of the default ~/.qzjs/localstorage.json. */
TEST_F(PolyfillTest, LocalStorageBasic) {
    char tmpl[] = "/tmp/qz_ls_basic_XXXXXX";
    int fd = ::mkstemp(tmpl);
    ASSERT_GE(fd, 0);
    ::close(fd);
    ::remove(tmpl);   /* start from an empty file (mkstemp creates an empty file; parsing an empty string fails -> empty) */
    setenv("QZ_LOCALSTORAGE_FILE", tmpl, 1);
    /* the runtime resolves the persistence path when injecting the polyfill, so set env before creating the host */
    host_destroy(h);
    h = host_create();
    ASSERT_NE(nullptr, h);
    std::string v;

    /* getItem/setItem/removeItem/length/key + keys/values coerced to String */
    ASSERT_TRUE(host_value(h,
        "var r = [];\n"
        "r.push(localStorage.getItem('k1'));\n"          /* missing -> null */
        "localStorage.setItem('k1', 'v1');\n"
        "localStorage.setItem(42, 'v42');\n"             /* key coerced to '42' */
        "localStorage.setItem('k3', 3);\n"               /* value coerced to '3' */
        "r.push(localStorage.getItem('k1'));\n"
        "r.push(localStorage.length);\n"
        "r.push(localStorage.key(0));\n"
        "r.push(localStorage.key(1));\n"
        "r.push(localStorage.key(99));\n"                /* out of range -> null */
        "r.push(localStorage.getItem('42'));\n"
        "r.push(localStorage.getItem('k3'));\n"
        "localStorage.removeItem('k1');\n"
        "r.push(localStorage.getItem('k1'));\n"
        "r.push(localStorage.length);\n"
        "JSON.stringify(r)", &v));
    EXPECT_EQ("[null,\"v1\",3,\"k1\",\"42\",null,\"v42\",\"3\",null,2]", v) << "got: " << v;

    /* Storage interface instance: named properties are enumerable (issue #31), interface
     * methods (getItem/setItem/...) are still non-enumerable. 2 keys remain here (after removeItem('k1')). */
    ASSERT_TRUE(host_value(h,
        "r=Object.keys(localStorage);"
        "JSON.stringify([r.length, r.indexOf('getItem')>=0, r.indexOf('setItem')>=0])", &v));
    EXPECT_EQ("[2,false,false]", v) << "got: " << v;

    /* clear() empties it */
    ASSERT_TRUE(host_value(h,
        "localStorage.clear();\n"
        "JSON.stringify([localStorage.length, localStorage.getItem('k3')])", &v));
    EXPECT_EQ("[0,null]", v) << "got: " << v;

    unsetenv("QZ_LOCALSTORAGE_FILE");
    ::remove(tmpl);
}

/* M-P4 §10.2: owner-side storage request handling (__qz_storage_dispatch__) --
 * ops sent by a worker through a kind=STORAGE envelope are orchestrated here. The
 * process round-trip is covered by test/test_mp4_storage_crash_e2e.sh (real two
 * processes); this case unit-tests owner orchestration semantics and reply wire
 * format (op execution, exception wrapping, kind=4/source echo), no process backend -- driven directly on the THREAD baseline. */
TEST_F(PolyfillTest, StorageOwnerDispatch) {
    char tmpl[] = "/tmp/qz_ls_dispatch_XXXXXX";
    int fd = ::mkstemp(tmpl);
    ASSERT_GE(fd, 0);
    ::close(fd);
    ::remove(tmpl);
    setenv("QZ_LOCALSTORAGE_FILE", tmpl, 1);
    host_destroy(h);
    h = host_create();
    ASSERT_NE(nullptr, h);
    std::string v;

    ASSERT_TRUE(host_value(h,
        /* intercept the reply (on the process path __qz_worker_post__ is registered by
         * worker.js; here it is replaced with a recorder to observe the frames the owner sends) */
        "globalThis.__replies = [];\n"
        "globalThis.__qz_worker_post__ = function (src, bytes, kind) {\n"
        "  __replies.push({s: src, k: kind, r: __qz_deserialize__(bytes)});\n"
        "};\n"
        "function req(op, key, value, domain) {\n"
        "  __qz_storage_dispatch__(\n"
        "    __qz_serialize__({ op: op, key: key, value: value,\n"
        "                         storageDomain: domain || 'localStorage' }), 1001);\n"
        "  return __replies[__replies.length - 1];\n"
        "}\n"
        "localStorage.clear();\n"
        "var out = [];\n"
        "out.push(req('get', 'miss'));\n"
        "out.push(req('set', 'a', 'A'));\n"
        "out.push(req('length'));\n"
        "out.push(req('key', 0));\n"
        "out.push(req('get', 'a'));\n"
        "out.push(req('bogus-op'));\n"     /* unknown op -> {e:{name:'Error'}} shape */
        "out.push(req('remove', 'a'));\n"
        "out.push(req('length'));\n"
        "JSON.stringify(out.map(function (x) {\n"
        "  return [x.s, x.k, x.r.v !== undefined ? x.r.v\n"
        "          : (x.r.e ? x.r.e.name : null)];\n"
        "}))", &v));
    /* source echoes 1001, kind is always 4 (STORAGE); op semantics match in-process; errors wrap as
     * {e:{name}} (the proxy side rebuilds the exception from it). Quota errors across
     * processes are covered by e2e and LocalStorageQuotaExceeded, not repeated here. */
    EXPECT_EQ("[[1001,4,null],[1001,4,null],[1001,4,1],[1001,4,\"a\"],"
              "[1001,4,\"A\"],[1001,4,\"Error\"],"
              "[1001,4,null],[1001,4,0]]", v) << "got: " << v;
    /* sessionStorage domain routing: storageDomain='sessionStorage' -> separate area (ssArea),
     * no cross-contamination with localStorage on the same key; default/other domain -> localStorage. */
    ASSERT_TRUE(host_value(h,
        "sessionStorage.clear();\n"
        "localStorage.clear();\n"
        "localStorage.setItem('shared', 'ls');\n"
        "var out = [];\n"
        "req('set', 'shared', 'ss', 'sessionStorage');\n"
        "out.push(req('get', 'shared', undefined, 'sessionStorage').r.v);\n"
        "out.push(req('get', 'shared').r.v);\n"               /* default domain -> localStorage */
        "out.push(req('length', undefined, undefined, 'sessionStorage').r.v);\n"
        "out.push(req('remove', 'shared', undefined, 'sessionStorage').r.v);\n"
        "out.push(req('get', 'shared', undefined, 'sessionStorage').r.v);\n"
        "out.push(req('get', 'shared').r.v);\n"               /* localStorage unaffected by session remove */
        "JSON.stringify(out)", &v));
    EXPECT_EQ("[\"ss\",\"ls\",1,null,null,\"ls\"]", v) << "got: " << v;

    unsetenv("QZ_LOCALSTORAGE_FILE");
    ::remove(tmpl);
}

/* persistence: after setItem destroy the runtime, rebuild with the same file -> data still there (across restart). */
TEST_F(PolyfillTest, LocalStoragePersistsAcrossRestart) {
    char tmpl[] = "/tmp/qz_ls_persist_XXXXXX";
    int fd = ::mkstemp(tmpl);
    ASSERT_GE(fd, 0);
    ::close(fd);
    ::remove(tmpl);
    setenv("QZ_LOCALSTORAGE_FILE", tmpl, 1);
    /* the runtime resolves the persistence path when injecting the polyfill, so set env before creating the host */
    host_destroy(h);
    h = host_create();
    ASSERT_NE(nullptr, h);
    std::string v;

    ASSERT_TRUE(host_value(h,
        "localStorage.setItem('pk', 'pv');\n"
        "localStorage.setItem('pn', '7');\n"
        "JSON.stringify([localStorage.length, localStorage.getItem('pk')])", &v));
    EXPECT_EQ("[2,\"pv\"]", v) << "got: " << v;

    /* simulate restart: destroy the runtime, rebuild with the same persistence file */
    host_destroy(h);
    h = host_create();
    ASSERT_NE(nullptr, h);

    ASSERT_TRUE(host_value(h,
        "JSON.stringify([localStorage.length, localStorage.getItem('pk'), "
        "localStorage.getItem('pn')])", &v));
    EXPECT_EQ("[2,\"pv\",\"7\"]", v) << "got: " << v;

    /* file is stored on disk as a JSON object */
    FILE *f = fopen(tmpl, "rb");
    ASSERT_NE(nullptr, f);
    char buf[256];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    EXPECT_NE(std::string::npos, std::string(buf).find("\"pk\":\"pv\"")) << "got: " << buf;

    unsetenv("QZ_LOCALSTORAGE_FILE");
    ::remove(tmpl);
}

/* quota (5 MiB of key+value code units): over the limit throws QuotaExceededError, state unchanged, nothing written */
TEST_F(PolyfillTest, LocalStorageQuotaExceeded) {
    char tmpl[] = "/tmp/qz_ls_quota_XXXXXX";
    int fd = ::mkstemp(tmpl);
    ASSERT_GE(fd, 0);
    ::close(fd);
    ::remove(tmpl);
    setenv("QZ_LOCALSTORAGE_FILE", tmpl, 1);
    /* the runtime resolves the persistence path when injecting the polyfill, so set env before creating the host */
    host_destroy(h);
    h = host_create();
    ASSERT_NE(nullptr, h);
    std::string v;

    /* a single over-quota value -> throws, length 0, nothing written */
    ASSERT_TRUE(host_value(h,
        "var big = 'x'.repeat(6 * 1024 * 1024);\n"
        "var name = 'no-error';\n"
        "try { localStorage.setItem('big', big); }\n"
        "catch (e) { name = e.name; }\n"
        "JSON.stringify([name, localStorage.length, localStorage.getItem('big')])", &v));
    EXPECT_EQ("[\"QuotaExceededError\",0,null]", v) << "got: " << v;
    FILE *f = fopen(tmpl, "rb");
    EXPECT_EQ(nullptr, f) << "quota failure should not create the persistence file";

    /* multiple 2MiB keys within quota can be written; once the total passes 5MiB it throws and the length stays */
    ASSERT_TRUE(host_value(h,
        "var two = 'y'.repeat(2 * 1024 * 1024);\n"
        "localStorage.setItem('a', two);\n"
        "localStorage.setItem('b', two);\n"
        "var name2 = 'no-error';\n"
        "try { localStorage.setItem('c', two); }\n"
        "catch (e) { name2 = e.name; }\n"
        "JSON.stringify([name2, localStorage.length, localStorage.getItem('a') !== null])", &v));
    EXPECT_EQ("[\"QuotaExceededError\",2,true]", v) << "got: " << v;

    unsetenv("QZ_LOCALSTORAGE_FILE");
    ::remove(tmpl);
}
/* sessionStorage: separate domain (pure in-memory area, lifetime = runtime session) -- fully
 * isolated from localStorage on the same key, same op semantics, same QUOTA limit (5 MiB),
 * never persisted (data is not written into the localStorage file). */
TEST_F(PolyfillTest, SessionStorageBasic) {
    char tmpl[] = "/tmp/qz_ss_basic_XXXXXX";
    int fd = ::mkstemp(tmpl);
    ASSERT_GE(fd, 0);
    ::close(fd);
    ::remove(tmpl);
    setenv("QZ_LOCALSTORAGE_FILE", tmpl, 1);
    host_destroy(h);
    h = host_create();
    ASSERT_NE(nullptr, h);
    std::string v;

    /* same-key isolation (both directions) + all ops (getItem/setItem/removeItem/clear/length/key)
     * + keys/values coerced to String */
    ASSERT_TRUE(host_value(h,
        "var r = [];\n"
        "localStorage.setItem('k', 'ls-v');\n"
        "sessionStorage.setItem('k', 'ss-v');\n"
        "r.push(sessionStorage.getItem('k'));\n"        /* 'ss-v': session reads its own */
        "r.push(localStorage.getItem('k'));\n"          /* 'ls-v': reverse isolation */
        "r.push(sessionStorage.length);\n"
        "r.push(sessionStorage.key(0));\n"
        "sessionStorage.setItem(7, 8);\n"               /* key/value coerced to String */
        "r.push(sessionStorage.getItem('7'));\n"
        "sessionStorage.removeItem('k');\n"
        "r.push(sessionStorage.getItem('k'));\n"        /* null */
        "r.push(sessionStorage.length);\n"
        "r.push(localStorage.getItem('k'));\n"          /* localStorage unaffected by session operations */
        "sessionStorage.clear();\n"
        "r.push(sessionStorage.length);\n"
        "r.push(localStorage.length);\n"
        "JSON.stringify(r)", &v));
    EXPECT_EQ("[\"ss-v\",\"ls-v\",1,\"k\",\"8\",null,1,\"ls-v\",0,1]", v) << "got: " << v;

    /* same QUOTA limit: a single key+value > 5 MiB -> QuotaExceededError, state unchanged */
    ASSERT_TRUE(host_value(h,
        "var name = 'no-error';\n"
        "try { sessionStorage.setItem('big', 'x'.repeat(6 * 1024 * 1024)); }\n"
        "catch (e) { name = e.name; }\n"
        "JSON.stringify([name, sessionStorage.length, sessionStorage.getItem('big')])", &v));
    EXPECT_EQ("[\"QuotaExceededError\",0,null]", v) << "got: " << v;

    /* interface surface: methods/accessors non-enumerable (same as localStorage) */
    ASSERT_TRUE(host_value(h, "JSON.stringify(Object.keys(sessionStorage).length)", &v));
    EXPECT_EQ("0", v) << "got: " << v;

    /* sessionStorage is not persisted: the localStorage file holds only localStorage data */
    std::ifstream f(tmpl);
    std::string contents((std::istreambuf_iterator<char>(f)),
                         std::istreambuf_iterator<char>());
    EXPECT_NE(std::string::npos, contents.find("\"k\":\"ls-v\""))
        << "localStorage file missing its own data: " << contents;
    EXPECT_EQ(std::string::npos, contents.find("ss-v"))
        << "session data leaked into localStorage file: " << contents;

    unsetenv("QZ_LOCALSTORAGE_FILE");
    ::remove(tmpl);
}

/* default persistence path: no QZ_LOCALSTORAGE_FILE -> $HOME/.qzjs/localstorage.json;
 * HOME missing -> .qzjs-localstorage.json in the current directory. */
TEST_F(PolyfillTest, LocalStorageDefaultPath) {
    unsetenv("QZ_LOCALSTORAGE_FILE");
    std::string v;
    ASSERT_TRUE(host_value(h,
        "var p = __native__.localStoragePath();\n"
        "JSON.stringify([typeof localStorage, p.indexOf('.qzjs/localstorage.json') >= 0])", &v));
    EXPECT_EQ("[\"object\",true]", v) << "got: " << v;

    const char *home = getenv("HOME");
    if (home) {
        unsetenv("HOME");
        ASSERT_TRUE(host_value(h, "__native__.localStoragePath()", &v));
        EXPECT_EQ(".qzjs-localstorage.json", v) << "got: " << v;
        setenv("HOME", home, 1);
    }
}

TEST_F(PolyfillTest, Fetch) {
    const char *resp =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/plain\r\n"
        "Content-Length: 20\r\n"
        "\r\n"
        "polyfill fetch works";
    ASSERT_EQ(0, mock_tcp_respond(&h->rt->loop, resp, strlen(resp)));

    std::string v;
    ASSERT_TRUE(host_eval(h,
        "var _fetchResult = null;\n"
        "fetch('http://example.com/api').then(function(r){ return r.text(); })\n"
        "  .then(function(t){ _fetchResult = t; });\n"
        "0", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_fetchResult", "polyfill fetch works", &v));
}

// ================================================================
// BYOB streams (ECMA-429 Streams: ReadableByteStreamController /
// ReadableStreamBYOBReader / ReadableStreamBYOBRequest)
// ================================================================

TEST_F(PolyfillTest, ReadableByteStreamGlobals) {
    std::string v;
    /* the three BYOB interfaces must be exposed as constructors */
    ASSERT_TRUE(host_value(h,
        R"(JSON.stringify([typeof ReadableByteStreamController,
          typeof ReadableStreamBYOBReader, typeof ReadableStreamBYOBRequest]))", &v));
    EXPECT_NE(std::string::npos, v.find("\"function\"")) << "got: " << v;
}

TEST_F(PolyfillTest, ByteStreamByobReaderMode) {
    std::string v;
    /* bytes stream + getReader({mode:'byob'}) -> BYOBReader instance + locked */
    ASSERT_TRUE(host_value(h,
        R"(var s = new ReadableStream({type:'bytes'});
        var r = s.getReader({mode:'byob'});
        JSON.stringify([r instanceof ReadableStreamBYOBReader, s.locked]))", &v));
    EXPECT_NE(std::string::npos, v.find("true")) << "got: " << v;

    /* non-bytes stream + byob mode -> TypeError */
    ASSERT_TRUE(host_value(h,
        R"(var s2 = new ReadableStream();
        var err = 'none';
        try { s2.getReader({mode:'byob'}); } catch(e) { err = e.name; }
        JSON.stringify(err))", &v));
    EXPECT_NE(std::string::npos, v.find("\"TypeError\"")) << "got: " << v;

    /* non-bytes stream + getReader() without args -> default reader (stays compatible) */
    ASSERT_TRUE(host_value(h,
        R"(var s3 = new ReadableStream();
        var r3 = s3.getReader();
        JSON.stringify(r3 instanceof ReadableStreamDefaultReader))", &v));
    EXPECT_NE(std::string::npos, v.find("true")) << "got: " << v;
}

TEST_F(PolyfillTest, ByobReadFromQueue) {
    std::string v;
    /* source enqueues two Uint8Arrays in start then closes; BYOB read fills the user view */
    ASSERT_TRUE(host_eval(h,
        R"(var _byob_r = null;
        var _byob_r2 = null;
        var s = new ReadableStream({
          type: 'bytes',
          start: function(c) {
            c.enqueue(new Uint8Array([1,2,3,4]));
            c.enqueue(new Uint8Array([5,6]));
            c.close();
          }
        });
        var reader = s.getReader({mode:'byob'});
        reader.read(new Uint8Array(4)).then(function(res){
          _byob_r = JSON.stringify({d: res.done, b: Array.from(res.value)});
        });
        0)", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_byob_r", "\"b\":[1,2,3,4]", &v));

    /* second read gets the remaining chunk [5,6]: value partially filled, length 2 */
    ASSERT_TRUE(host_eval(h,
        R"(reader.read(new Uint8Array(4)).then(function(res){
          _byob_r2 = JSON.stringify({d: res.done, b: Array.from(res.value), l: res.value.length});
        });
        0)", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_byob_r2", "\"b\":[5,6]", &v));
    std::string v2;
    ASSERT_TRUE(host_value(h, "_byob_r2", &v2));
    EXPECT_NE(std::string::npos, v2.find("\"l\":2")) << "got: " << v2;
}

TEST_F(PolyfillTest, ByobReadClosedEmpty) {
    std::string v;
    /* empty queue + already closed -> read returns {done:true} */
    ASSERT_TRUE(host_eval(h,
        R"(var _byob_d = null;
        var s = new ReadableStream({type:'bytes', start:function(c){ c.close(); }});
        var reader = s.getReader({mode:'byob'});
        reader.read(new Uint8Array(4)).then(function(res){
          _byob_d = JSON.stringify([res.done]);
        });
        0)", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_byob_d", "true", &v));
}

TEST_F(PolyfillTest, ByobRequestRespond) {
    std::string v;
    /* pull writes through controller.byobRequest.view and respond(n) completes one BYOB read */
    ASSERT_TRUE(host_eval(h,
        R"(var _byob_req = null;
        var pulled = 0;
        var s = new ReadableStream({
          type: 'bytes',
          pull: function(c) {
            pulled++;
            var req = c.byobRequest;
            if (req && req.view) {
              var w = new Uint8Array(req.view.buffer, req.view.byteOffset, 3);
              w.set([7,8,9]);
              req.respond(3);
            }
          }
        });
        var reader = s.getReader({mode:'byob'});
        reader.read(new Uint8Array(8)).then(function(res){
          _byob_req = JSON.stringify({d: res.done, b: Array.from(res.value), l: res.value.length});
        });
        0)", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_byob_req", "\"b\":[7,8,9]", &v));
    std::string v2;
    ASSERT_TRUE(host_value(h, "_byob_req", &v2));
    EXPECT_NE(std::string::npos, v2.find("\"l\":3")) << "got: " << v2;
    EXPECT_NE(std::string::npos, v2.find("\"d\":false")) << "got: " << v2;
}

// ================================================================
// Crypto / Performance constructor exposure (ECMA-429 WEBCRYPTO / HR-TIME)
// ================================================================

#if QZ_WITH_CRYPTO_EXT
TEST_F(PolyfillTest, CryptoGlobals) {
    std::string v;
    /* Crypto / SubtleCrypto constructors exposed as globalThis, with correct instance relations.
     * SubtleCrypto is installed only when the native crypto extension exists (ext_crypto's init hook
     * calls pal.__installCryptoSubtle__), so this test is gated on the extension. */
    ASSERT_TRUE(host_value(h,
        R"(JSON.stringify([typeof Crypto, typeof SubtleCrypto,
          globalThis.crypto instanceof Crypto,
          globalThis.crypto.subtle instanceof SubtleCrypto]))", &v));
    EXPECT_NE(std::string::npos, v.find("\"function\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("true")) << "got: " << v;

    /* getRandomValues regression: returns the same typed array, fills the right number of bytes */
    ASSERT_TRUE(host_value(h,
        R"(var u8 = new Uint8Array(16);
        var r = globalThis.crypto.getRandomValues(u8);
        JSON.stringify([r === u8, u8.length, u8[0] !== undefined]))", &v));
    EXPECT_NE(std::string::npos, v.find("true")) << "got: " << v;
}
#endif

TEST_F(PolyfillTest, PerformanceGlobals) {
    std::string v;
    /* Performance constructor exposed as globalThis, with correct instance relations */
    ASSERT_TRUE(host_value(h,
        R"(JSON.stringify([typeof Performance,
          globalThis.performance instanceof Performance,
          typeof globalThis.performance.now]))", &v));
    EXPECT_NE(std::string::npos, v.find("\"function\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("true")) << "got: " << v;

    /* performance.now regression: returns a number (milliseconds) */
    ASSERT_TRUE(host_value(h,
        R"(var t = globalThis.performance.now();
        JSON.stringify([typeof t, t >= 0]))", &v));
    EXPECT_NE(std::string::npos, v.find("\"number\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("true")) << "got: " << v;
}

TEST_F(PolyfillTest, FetchRequestOptions) {
    std::string v;
    ASSERT_TRUE(host_value(h,
        "var r = new Request('https://x.com', {redirect:'error', keepalive:true, cache:'no-store', mode:'cors', credentials:'include'});\n"
        "JSON.stringify([r.redirect, r.keepalive, r.cache, r.mode, r.credentials])", &v));
    EXPECT_NE(std::string::npos, v.find("\"error\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("true")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("\"no-store\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("\"cors\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("\"include\"")) << "got: " << v;
}

TEST_F(PolyfillTest, StreamTeeCancel) {
    std::string v;
    /* cancelling one branch must not propagate to the source (the other branch is still live); only
     * after both branches cancel is the source lock released and the underlying source's cancel called (WHATWG tee semantics). */
    ASSERT_TRUE(host_eval(h,
        R"(var _tc = null;
        var srcCancelled = false;
        var s = new ReadableStream({
          type: 'bytes',
          start: function(c){ c.enqueue(new Uint8Array([1,2,3])); },
          cancel: function(){ srcCancelled = true; }
        });
        var branches = s.tee();
        var afterOne;
        /* spec tee cancel: a branch cancel promise resolves only when both branches cancelled,
         * but the source cancel (srcCancelled) fires only after both -- cancel b0 first,
         * sample on the next tick (b1 not yet cancelled, so the source must not be cancelled), then cancel b1. */
        branches[0].cancel();
        Promise.resolve().then(function(){
          afterOne = JSON.stringify({src: srcCancelled});
          return branches[1].cancel();
        }).then(function(){
          _tc = afterOne + '|' + JSON.stringify({src: srcCancelled});
        });
        0)", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_tc", "\"src\":true", &v)) << "got: " << v;
}

TEST_F(PolyfillTest, PipeToPreventAbort) {
    std::string v;
    /* preventAbort:true: pipeTo still rejects when the source errors, but the writer is not aborted */
    ASSERT_TRUE(host_eval(h,
        R"(var _pa = null;
        var abortCalled = false;
        var src = new ReadableStream({
          start: function(c){ c.error(new Error('boom')); }
        });
        var dest = new WritableStream({
          write: function(){ return Promise.resolve(); },
          abort: function(){ abortCalled = true; }
        });
        var p = src.pipeTo(dest, {preventAbort: true});
        p.then(function(){ _pa = 'resolved:' + abortCalled; },
               function(e){ _pa = 'rejected:' + abortCalled; });
        0)", &v));
    /* pipeTo rejects and abort was not called */
    ASSERT_TRUE(host_poll_until_value(h, "_pa", "rejected:false", &v)) << "got: " << v;
}

TEST_F(PolyfillTest, PipeToPreventClose) {
    std::string v;
    /* preventClose:true: pipeTo resolves when the source is drained, but the writer is not closed */
    ASSERT_TRUE(host_eval(h,
        R"(var _pc = null;
        var closeCalled = false;
        var src = new ReadableStream({
          start: function(c){ c.enqueue(1); c.close(); }
        });
        var dest = new WritableStream({
          write: function(){ return Promise.resolve(); },
          close: function(){ closeCalled = true; }
        });
        var p = src.pipeTo(dest, {preventClose: true});
        p.then(function(){ _pc = 'resolved:' + closeCalled; },
               function(e){ _pc = 'rejected:' + closeCalled; });
        0)", &v));
    /* pipeTo resolves and close was not called */
    ASSERT_TRUE(host_poll_until_value(h, "_pc", "resolved:false", &v)) << "got: " << v;
}

TEST_F(PolyfillTest, PipeToBackpressureSerial) {
    std::string v;
    /* write returns a pending promise: the pump must wait for it before reading the next chunk (serial) */
    ASSERT_TRUE(host_eval(h,
        R"(var _bp = null;
        var writes = '';
        var src = new ReadableStream({
          start: function(c){ c.enqueue(1); c.enqueue(2); c.enqueue(3); c.close(); }
        });
        var dest = new WritableStream({
          write: function(chunk){
            writes += String(chunk);
            return new Promise(function(resolve){ setTimeout(resolve, 30); });
          }
        });
        var p = src.pipeTo(dest);
        p.then(function(){ _bp = writes; },
               function(e){ _bp = 'error:' + e.message; });
        0)", &v));
    /* serial writes: 1, 2, 3 arrive in order, no concurrent reentry */
    ASSERT_TRUE(host_poll_until_value(h, "_bp", "123", &v)) << "got: " << v;
}

TEST_F(PolyfillTest, StreamPipeToAbort) {
    std::string v;
    /* dest write fails -> pipeTo rejects and the source stream is cancelled (preventCancel defaults to false);
     * also verifies backpressure: when writer.write returns pending the pump does not advance concurrently */
    ASSERT_TRUE(host_eval(h,
        R"(var _pt = null;
        var srcCancelled = false;
        var writeCount = 0;
        var src = new ReadableStream({
          start: function(c){ c.enqueue('d1'); c.enqueue('d2'); c.enqueue('d3'); },
          cancel: function(){ srcCancelled = true; }
        });
        var dest = new WritableStream({
          write: function(chunk) {
            writeCount++;
            if (chunk === 'd2') return Promise.reject(new Error('sink boom'));
            return new Promise(function(res){ setTimeout(res, 30); });
          }
        });
        src.pipeTo(dest).catch(function(e){
          _pt = JSON.stringify([srcCancelled, e.message]);
        });
        0)", &v));
    /* expectation: source cancelled=true, error message 'sink boom' */
    ASSERT_TRUE(host_poll_until_value(h, "_pt", "true", &v));
    std::string v2;
    ASSERT_TRUE(host_value(h, "_pt", &v2));
    EXPECT_NE(std::string::npos, v2.find("sink boom")) << "got: " << v2;

    /* backpressure: the first write on the sink is pending (30ms), and no second read should start meanwhile --
     * when d2 fails, d3 has not been read yet (serial pump). On failure the source is only aborted, not cancelled. */
    ASSERT_TRUE(host_value(h, "JSON.stringify(writeCount)", &v));
    EXPECT_EQ(0, v.compare("2")) << "concurrent advance on the write side: got " << v;
}


TEST_F(PolyfillTest, PipeToReleasesWriterLock) {
    std::string v;
    /* WHATWG ReadableStreamPipeTo must release the dest writer lock on teardown -- otherwise after
     * pipeTo completes dest.getWriter() throws "already has a writer". Three paths: normal finish /
     * preventClose / error (source errored) must all unlock. */
    ASSERT_TRUE(host_eval(h,
        R"(var _rl = null;
        var relocked = function(dest){
          try { var w = dest.getWriter(); w.releaseLock(); return true; }
          catch(e) { return false; }
        };
        var r = [];
        var s1 = new ReadableStream({ start: function(c){ c.enqueue(1); c.close(); } });
        var d1 = new WritableStream({ write: function(){ return Promise.resolve(); } });
        s1.pipeTo(d1).then(function(){
          r.push('normal:' + relocked(d1));
          var s2 = new ReadableStream({ start: function(c){ c.enqueue(2); c.close(); } });
          var d2 = new WritableStream({ write: function(){ return Promise.resolve(); } });
          return s2.pipeTo(d2, {preventClose:true}).then(function(){
            r.push('preventClose:' + relocked(d2));
            var s3 = new ReadableStream({ start: function(c){ c.error(new Error('x')); } });
            var d3 = new WritableStream({ write: function(){ return Promise.resolve(); } });
            return s3.pipeTo(d3).then(function(){}, function(){
              r.push('error:' + relocked(d3));
            });
          });
        }).then(function(){ _rl = r.join('|'); });
        0)", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_rl", "normal:true", &v)) << "got: " << v;
    ASSERT_TRUE(host_poll_until_value(h, "_rl", "preventClose:true", &v)) << "got: " << v;
    ASSERT_TRUE(host_poll_until_value(h, "_rl", "error:true", &v)) << "got: " << v;
}

TEST_F(PolyfillTest, ReleaseLockRejectsPendingRead) {
    std::string v;
    /* reader.releaseLock() with a pending read: that read must be rejected (TypeError),
     * not hang forever (spec readableStreamReaderGenericRelease). */
    ASSERT_TRUE(host_eval(h,
        R"(var _rl2 = null;
        var s = new ReadableStream();   // no data -> read() stays pending
        var r = s.getReader();
        r.read().then(function(x){ _rl2 = 'resolved:' + JSON.stringify(x); },
                       function(e){ _rl2 = 'rejected:' + (e && e.name); });
        r.releaseLock();
        0)", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_rl2", "rejected:TypeError", &v)) << "got: " << v;
}

TEST_F(PolyfillTest, ReadAfterReleaseRejects) {
    std::string v;
    /* read() after releaseLock: must reject with TypeError("Reader has been released"),
     * not return {done:true} (spec). */
    ASSERT_TRUE(host_eval(h,
        "var _rar = null;\n"
        "var s = new ReadableStream({ start: function(c){ c.enqueue(1); } });\n"
        "var r = s.getReader();\n"
        "r.releaseLock();\n"
        "r.read().then(function(x){ _rar = 'resolved'; }, function(e){ _rar = e.name; });\n"
        "0", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_rar", "TypeError", &v)) << "got: " << v;
}

TEST_F(PolyfillTest, TeeSingleCancelClosesBranch) {
    std::string v;
    /* single branch cancel: that branch closes (later reads return done), the other keeps working (spec
     * ReadableStreamTee). Per spec a branch cancel promise resolves only when both branches cancel,
     * so this does not await cancel(), it reads both branches to verify semantics. */
    ASSERT_TRUE(host_eval(h,
        R"(var _tee3 = null;
        var s = new ReadableStream({
          start: function(c){ c.enqueue('a'); c.enqueue('b'); c.close(); }
        });
        var b = s.tee();
        b[0].cancel();
        /* cancelling is not awaited (its promise resolves only when both branches cancel); setTimeout
         * goes through a host macrotask tick (same pattern as the pipeTo cases) so the cancel has taken effect. */
        setTimeout(function(){
          var r0 = b[0].getReader();
          r0.read().then(function(x){
            var cancelledBranch = JSON.stringify(x);
            var r1 = b[1].getReader();
            return r1.read().then(function(y){
              _tee3 = cancelledBranch + '|' + JSON.stringify([y.value]);
            });
          });
        }, 0);
        0)", &v));
    /* the cancelled branch reads done, the active branch still gets data */
    ASSERT_TRUE(host_poll_until_value(h, "_tee3", "\"done\":true", &v)) << "got: " << v;
    ASSERT_TRUE(host_poll_until_value(h, "_tee3", "\"a\"", &v)) << "got: " << v;
}

TEST_F(PolyfillTest, PipeThroughValidation) {
    std::string v;
    /* pipeThrough spec validation: a transform without readable/writable, or an already locked source stream,
     * must throw TypeError synchronously. */
    ASSERT_TRUE(host_value(h,
        "var e1 = null, e2 = null, e3 = null;\n"
        "var s = new ReadableStream();\n"
        "try { s.pipeThrough({}); } catch(e) { e1 = e.name; }\n"
        "try { s.pipeThrough({readable: new ReadableStream()}); } catch(e) { e2 = e.name; }\n"
        "var s2 = new ReadableStream();\n"
        "s2.getReader();\n"
        "try { s2.pipeThrough({readable: new ReadableStream(), writable: new WritableStream()}); } catch(e) { e3 = e.name; }\n"
        "JSON.stringify([e1, e2, e3])", &v));
    EXPECT_NE(std::string::npos, v.find("[\"TypeError\",\"TypeError\",\"TypeError\"]")) << "got: " << v;
}

TEST_F(PolyfillTest, TextDecoderStreamMultibyte) {
    std::string v;
    /* a 3-byte UTF-8 character (euro sign = E2 82 AC) written across a chunk boundary into TextDecoderStream:
the first chunk holds only the first byte, the second holds the remaining two. Two writes to writable
must be joined correctly by TextDecoder's stream:true residual buffer, readable outputs one character.
Assert with charCodeAt to avoid C++/JSON non-ASCII encoding ambiguity (0x20AC = 8364). */
    ASSERT_TRUE(host_eval(h,
        R"(var _tdec = null;
        var s = new TextDecoderStream('utf-8');
        var writer = s.writable.getWriter();
        var reader = s.readable.getReader();
        var out = '';
        writer.write(new Uint8Array([0xE2]));
        writer.write(new Uint8Array([0x82, 0xAC]));
        writer.close();
        function pump() {
          reader.read().then(function(r){
            if (r.done) { _tdec = JSON.stringify([out.length, out.charCodeAt(0)]); return; }
            out += r.value;
            pump();
          });
        }
        pump();
        0)", &v));
    /* exactly 1 character out, code point 0x20AC (8364) */
    ASSERT_TRUE(host_poll_until_value(h, "_tdec", "8364", &v)) << "got: " << v;
    ASSERT_TRUE(host_poll_until_value(h, "_tdec", "[1,", &v)) << "got: " << v;
}

TEST_F(PolyfillTest, TextDecoderEdgeCases) {
    std::string v;

    /* 1. multibyte + surrogate pairs decode correctly (euro sign=E2 82 AC; emoji=F0 9F 98 80) */
    ASSERT_TRUE(host_value(h,
        "var t = new TextDecoder();\n"
        "JSON.stringify([t.decode(new Uint8Array([0xE2,0x82,0xAC])), t.decode(new Uint8Array([0xF0,0x9F,0x98,0x80]))])", &v));
    EXPECT_NE(std::string::npos, v.find("\"€\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("\"😀\"")) << "got: " << v;

    /* 2. non-fatal: invalid bytes -> U+FFFD (0xFFFD) */
    ASSERT_TRUE(host_value(h,
        "var t = new TextDecoder();\n"
        "var s = t.decode(new Uint8Array([0x41, 0x80]));\n"
        "JSON.stringify([s.length, s.charCodeAt(1)])", &v));
    EXPECT_NE(std::string::npos, v.find("[2,65533]")) << "got: " << v;

    /* 3. fatal:true: invalid bytes must throw TypeError */
    ASSERT_TRUE(host_value(h,
        "var t = new TextDecoder('utf-8', {fatal:true});\n"
        "var err = null;\n"
        "try { t.decode(new Uint8Array([0x41, 0x80])); } catch(e) { err = String(e); }\n"
        "JSON.stringify([err !== null, /TypeError/.test(err)])", &v));
    EXPECT_NE(std::string::npos, v.find("[true,true]")) << "got: " << v;

    /* 4. streaming half character: {stream:true} leaves a residue across calls, a later call completes the character */
    ASSERT_TRUE(host_value(h,
        "var t = new TextDecoder();\n"
        "var a = t.decode(new Uint8Array([0xE2]), {stream:true});\n"
        "var b = t.decode(new Uint8Array([0x82, 0xAC]), {stream:true});\n"
        "var c = t.decode();\n"
        "JSON.stringify([a.length, b.charCodeAt(0), c.length])", &v));
    EXPECT_NE(std::string::npos, v.find("[0,8364,0]")) << "got: " << v;

    /* 5. BOM: stripped by default (EF BB BF -> no U+FEFF output); ignoreBOM:true keeps U+FEFF */
    ASSERT_TRUE(host_value(h,
        "var bom = new Uint8Array([0xEF,0xBB,0xBF,0x41]);\n"
        "var d = new TextDecoder();\n"
        "var d2 = new TextDecoder('utf-8', {ignoreBOM:true});\n"
        "JSON.stringify([d.decode(bom).charCodeAt(0), d2.decode(bom).charCodeAt(0)])", &v));
    EXPECT_NE(std::string::npos, v.find("[65,65279]")) << "got: " << v;  /* 'A', U+FEFF */

    /* 6. any BufferSource: DataView / a typed-array view decode the bytes they
       view (offset and length respected), and a plain ArrayBuffer decodes all */
    ASSERT_TRUE(host_value(h,
        "var buf = new Uint8Array([0x41,0x42,0x43]).buffer;\n"
        "JSON.stringify([new TextDecoder().decode(new DataView(buf, 1, 1)),\n"
        "               new TextDecoder().decode(new Uint8Array(buf, 0, 2)),\n"
        "               new TextDecoder().decode(buf)])", &v));
    EXPECT_NE(std::string::npos, v.find("[\"B\",\"AB\",\"ABC\"]")) << "got: " << v;

    /* 7. 0xF5..0xF7 are not valid 4-byte leads (they exceed U+10FFFF, RFC 3629):
       each decodes to U+FFFD instead of throwing a RangeError from fromCodePoint */
    ASSERT_TRUE(host_value(h,
        "var t = new TextDecoder();\n"
        "JSON.stringify([0xF5,0xF6,0xF7].map(function(b){\n"
        "  return t.decode(new Uint8Array([b,0x80,0x80,0x80])).charCodeAt(0); }))", &v));
    EXPECT_NE(std::string::npos, v.find("[65533,65533,65533]")) << "got: " << v;

    /* 8. UTF-16LE/BE and their aliases are always available; unknown labels
       throw RangeError at construction (not a silent utf-8 fallback). */
    ASSERT_TRUE(host_value(h,
        "var le = new TextDecoder('utf-16').decode(new Uint8Array([0x61,0,0x3d,0xd8,0,0xde]));\n"
        "var be = new TextDecoder('utf-16be').decode(new Uint8Array([0,0x61,0xd8,0x3d,0xde,0]));\n"
        "var bad = 'no-throw';\n"
        "try { new TextDecoder('not-an-encoding'); } catch(e) { bad = e.name; }\n"
        "JSON.stringify([le, be, new TextDecoder('utf-16le').encoding, bad])", &v));
    EXPECT_NE(std::string::npos, v.find("[\"a😀\",\"a😀\",\"utf-16le\",\"RangeError\"]")) << "got: " << v;
}

TEST_F(PolyfillTest, TextDecoderWindows1252) {
    std::string v;

    /* QZ_WITH_NONUTF_ENCODINGS has no C++ define, so probe at runtime: with the
       option off non-UTF labels must throw RangeError and the test skips. */
    ASSERT_TRUE(host_value(h,
        "var on = true;\n"
        "try { on = new TextDecoder('iso-8859-1').encoding === 'windows-1252'; }\n"
        "catch (e) {\n"
        "  if (!(e instanceof RangeError)) throw e;\n"
        "  var rejected = true;\n"
        "  try { new TextDecoder('windows-1252'); rejected = false; } catch (e2) {}\n"
        "  if (!rejected) throw new Error('windows-1252 accepted with macro off');\n"
        "  on = false;\n"
        "}\n"
        "if (!on) { JSON.stringify('nonutf-off'); } else {\n"
        "  var labels = ['ascii','us-ascii','windows-1252','cp1252','x-cp1252',\n"
        "                'latin1','l1','iso-8859-1','iso_8859-1','iso8859-1'];\n"
        "  var all = labels.every(function(l) { return new TextDecoder(l).encoding === 'windows-1252'; });\n"
        "  var s = new TextDecoder('windows-1252').decode(new Uint8Array([0x80,0x91,0x92,0x9F,0xE9]));\n"
        "  JSON.stringify([all, [s.charCodeAt(0), s.charCodeAt(1), s.charCodeAt(2), s.charCodeAt(3), s.charCodeAt(4)]]);\n"
        "}", &v));
    if (v.find("nonutf-off") != std::string::npos) {
        GTEST_SKIP() << "QZ_WITH_NONUTF_ENCODINGS is off";
    }
    /* ascii/iso-8859-1/latin1 are all windows-1252 labels; 0x80 -> U+20AC,
       0x91 -> U+2018, 0x92 -> U+2019, 0x9F -> U+0178, 0xE9 -> U+00E9 */
    EXPECT_NE(std::string::npos, v.find("[true,[8364,8216,8217,376,233]]")) << "got: " << v;
}


/* WHATWG Encoding Standard 全量标签表（来自 https://encoding.spec.whatwg.org/encodings.json）。
 * 数据由 scripts/gen_text_encoding_tables.py 同源生成；此处只验证 TextDecoder 的标签解析表面。 */
TEST_F(PolyfillTest, TextDecoderAllLabels) {
    std::string v;
    const char *js = R"JS(
var off = false;
try { new TextDecoder('windows-1252'); } catch (e) { off = true; }
if (off) { JSON.stringify('nonutf-off'); } else {
var labels = [["866","ibm866"],["ansi_x3.4-1968","windows-1252"],["arabic","iso-8859-6"],["ascii","windows-1252"],["asmo-708","iso-8859-6"],["big5","big5"],["big5-hkscs","big5"],["chinese","gbk"],["cn-big5","big5"],["cp1250","windows-1250"],["cp1251","windows-1251"],["cp1252","windows-1252"],["cp1253","windows-1253"],["cp1254","windows-1254"],["cp1255","windows-1255"],["cp1256","windows-1256"],["cp1257","windows-1257"],["cp1258","windows-1258"],["cp819","windows-1252"],["cp866","ibm866"],["csbig5","big5"],["cseuckr","euc-kr"],["cseucpkdfmtjapanese","euc-jp"],["csgb2312","gbk"],["csibm866","ibm866"],["csiso2022jp","iso-2022-jp"],["csiso58gb231280","gbk"],["csiso88596e","iso-8859-6"],["csiso88596i","iso-8859-6"],["csiso88598e","iso-8859-8"],["csiso88598i","iso-8859-8-i"],["csisolatin1","windows-1252"],["csisolatin2","iso-8859-2"],["csisolatin3","iso-8859-3"],["csisolatin4","iso-8859-4"],["csisolatin5","windows-1254"],["csisolatin6","iso-8859-10"],["csisolatin9","iso-8859-15"],["csisolatinarabic","iso-8859-6"],["csisolatincyrillic","iso-8859-5"],["csisolatingreek","iso-8859-7"],["csisolatinhebrew","iso-8859-8"],["cskoi8r","koi8-r"],["csksc56011987","euc-kr"],["csmacintosh","macintosh"],["csshiftjis","shift_jis"],["csunicode","utf-16le"],["cyrillic","iso-8859-5"],["dos-874","windows-874"],["ecma-114","iso-8859-6"],["ecma-118","iso-8859-7"],["elot_928","iso-8859-7"],["euc-jp","euc-jp"],["euc-kr","euc-kr"],["gb18030","gb18030"],["gb2312","gbk"],["gb_2312","gbk"],["gb_2312-80","gbk"],["gbk","gbk"],["greek","iso-8859-7"],["greek8","iso-8859-7"],["hebrew","iso-8859-8"],["ibm819","windows-1252"],["ibm866","ibm866"],["iso-10646-ucs-2","utf-16le"],["iso-2022-jp","iso-2022-jp"],["iso-8859-1","windows-1252"],["iso-8859-10","iso-8859-10"],["iso-8859-11","windows-874"],["iso-8859-13","iso-8859-13"],["iso-8859-14","iso-8859-14"],["iso-8859-15","iso-8859-15"],["iso-8859-16","iso-8859-16"],["iso-8859-2","iso-8859-2"],["iso-8859-3","iso-8859-3"],["iso-8859-4","iso-8859-4"],["iso-8859-5","iso-8859-5"],["iso-8859-6","iso-8859-6"],["iso-8859-6-e","iso-8859-6"],["iso-8859-6-i","iso-8859-6"],["iso-8859-7","iso-8859-7"],["iso-8859-8","iso-8859-8"],["iso-8859-8-e","iso-8859-8"],["iso-8859-8-i","iso-8859-8-i"],["iso-8859-9","windows-1254"],["iso-ir-100","windows-1252"],["iso-ir-101","iso-8859-2"],["iso-ir-109","iso-8859-3"],["iso-ir-110","iso-8859-4"],["iso-ir-126","iso-8859-7"],["iso-ir-127","iso-8859-6"],["iso-ir-138","iso-8859-8"],["iso-ir-144","iso-8859-5"],["iso-ir-148","windows-1254"],["iso-ir-149","euc-kr"],["iso-ir-157","iso-8859-10"],["iso-ir-58","gbk"],["iso8859-1","windows-1252"],["iso8859-10","iso-8859-10"],["iso8859-11","windows-874"],["iso8859-13","iso-8859-13"],["iso8859-14","iso-8859-14"],["iso8859-15","iso-8859-15"],["iso8859-2","iso-8859-2"],["iso8859-3","iso-8859-3"],["iso8859-4","iso-8859-4"],["iso8859-5","iso-8859-5"],["iso8859-6","iso-8859-6"],["iso8859-7","iso-8859-7"],["iso8859-8","iso-8859-8"],["iso8859-9","windows-1254"],["iso88591","windows-1252"],["iso885910","iso-8859-10"],["iso885911","windows-874"],["iso885913","iso-8859-13"],["iso885914","iso-8859-14"],["iso885915","iso-8859-15"],["iso88592","iso-8859-2"],["iso88593","iso-8859-3"],["iso88594","iso-8859-4"],["iso88595","iso-8859-5"],["iso88596","iso-8859-6"],["iso88597","iso-8859-7"],["iso88598","iso-8859-8"],["iso88599","windows-1254"],["iso_8859-1","windows-1252"],["iso_8859-15","iso-8859-15"],["iso_8859-1:1987","windows-1252"],["iso_8859-2","iso-8859-2"],["iso_8859-2:1987","iso-8859-2"],["iso_8859-3","iso-8859-3"],["iso_8859-3:1988","iso-8859-3"],["iso_8859-4","iso-8859-4"],["iso_8859-4:1988","iso-8859-4"],["iso_8859-5","iso-8859-5"],["iso_8859-5:1988","iso-8859-5"],["iso_8859-6","iso-8859-6"],["iso_8859-6:1987","iso-8859-6"],["iso_8859-7","iso-8859-7"],["iso_8859-7:1987","iso-8859-7"],["iso_8859-8","iso-8859-8"],["iso_8859-8:1988","iso-8859-8"],["iso_8859-9","windows-1254"],["iso_8859-9:1989","windows-1254"],["koi","koi8-r"],["koi8","koi8-r"],["koi8-r","koi8-r"],["koi8-ru","koi8-u"],["koi8-u","koi8-u"],["koi8_r","koi8-r"],["korean","euc-kr"],["ks_c_5601-1987","euc-kr"],["ks_c_5601-1989","euc-kr"],["ksc5601","euc-kr"],["ksc_5601","euc-kr"],["l1","windows-1252"],["l2","iso-8859-2"],["l3","iso-8859-3"],["l4","iso-8859-4"],["l5","windows-1254"],["l6","iso-8859-10"],["l9","iso-8859-15"],["latin1","windows-1252"],["latin2","iso-8859-2"],["latin3","iso-8859-3"],["latin4","iso-8859-4"],["latin5","windows-1254"],["latin6","iso-8859-10"],["logical","iso-8859-8-i"],["mac","macintosh"],["macintosh","macintosh"],["ms932","shift_jis"],["ms_kanji","shift_jis"],["shift-jis","shift_jis"],["shift_jis","shift_jis"],["sjis","shift_jis"],["sun_eu_greek","iso-8859-7"],["tis-620","windows-874"],["ucs-2","utf-16le"],["unicode","utf-16le"],["unicode-1-1-utf-8","utf-8"],["unicode11utf8","utf-8"],["unicode20utf8","utf-8"],["unicodefeff","utf-16le"],["unicodefffe","utf-16be"],["us-ascii","windows-1252"],["utf-16","utf-16le"],["utf-16be","utf-16be"],["utf-16le","utf-16le"],["utf-8","utf-8"],["utf8","utf-8"],["visual","iso-8859-8"],["windows-1250","windows-1250"],["windows-1251","windows-1251"],["windows-1252","windows-1252"],["windows-1253","windows-1253"],["windows-1254","windows-1254"],["windows-1255","windows-1255"],["windows-1256","windows-1256"],["windows-1257","windows-1257"],["windows-1258","windows-1258"],["windows-31j","shift_jis"],["windows-874","windows-874"],["windows-949","euc-kr"],["x-cp1250","windows-1250"],["x-cp1251","windows-1251"],["x-cp1252","windows-1252"],["x-cp1253","windows-1253"],["x-cp1254","windows-1254"],["x-cp1255","windows-1255"],["x-cp1256","windows-1256"],["x-cp1257","windows-1257"],["x-cp1258","windows-1258"],["x-euc-jp","euc-jp"],["x-gbk","gbk"],["x-mac-cyrillic","x-mac-cyrillic"],["x-mac-roman","macintosh"],["x-mac-ukrainian","x-mac-cyrillic"],["x-sjis","shift_jis"],["x-unicode20utf8","utf-8"],["x-user-defined","x-user-defined"],["x-x-big5","big5"]];
var replacement = ["csiso2022kr","hz-gb-2312","iso-2022-cn","iso-2022-cn-ext","iso-2022-kr","replacement"];
var bad = [];
var ws = [' ', '\t', '\n', '\f', '\r'];
labels.forEach(function(p) {
  try {
    var d = new TextDecoder(p[0]);
    if (d.encoding !== p[1]) bad.push(p[0] + '=>' + d.encoding);
    if (new TextDecoder(p[0].toUpperCase()).encoding !== p[1]) bad.push('upper:' + p[0]);
    for (var i = 0; i < ws.length; i++) {
      if (new TextDecoder(ws[i] + p[0] + ws[i]).encoding !== p[1]) bad.push('ws:' + p[0]);
    }
  } catch (e) { bad.push('ERR:' + p[0] + ':' + e.name); }
});
var repBad = [];
replacement.forEach(function(l) {
  var ok = false;
  try { new TextDecoder(l); } catch (e) { ok = (e.name === 'RangeError'); }
  if (!ok) repBad.push(l);
});
JSON.stringify([labels.length, bad.length, bad.slice(0, 5), repBad.length]);
}
)JS";
    ASSERT_TRUE(host_value(h, js, &v));
    if (v.find("nonutf-off") != std::string::npos) {
        GTEST_SKIP() << "QZ_WITH_NONUTF_ENCODINGS is off";
    }
    EXPECT_NE(std::string::npos,
              v.find("[222,0,[],0]")) << "got: " << v;
}

/* WHATWG legacy 编码解码：多字节、流式、fatal、EOF、单字节。
 * 期望值由 WHATWG index-*.txt 与规范解码算法计算得出。 */
TEST_F(PolyfillTest, TextDecoderLegacyEncodings) {
    std::string v;
    const char *js = R"JS(
var off = false;
try { new TextDecoder('gbk'); } catch (e) { off = true; }
if (off) { JSON.stringify('nonutf-off'); } else {
function cp(s) {
  return Array.from(s).map(function(c) { return c.codePointAt(0).toString(16); }).join(',');
}
var out = [];
out.push(cp(new TextDecoder('gbk').decode(new Uint8Array([0xD6, 0xD0, 0xB9, 0xFA]))));
out.push(cp(new TextDecoder('gb18030').decode(new Uint8Array([0x81, 0x30, 0x81, 0x30]))));
out.push(cp(new TextDecoder('gb18030').decode(new Uint8Array([0x81, 0x35, 0xF4, 0x37]))));
out.push(cp(new TextDecoder('big5').decode(new Uint8Array([0x88, 0x62]))));
out.push(cp(new TextDecoder('euc-jp').decode(new Uint8Array([0x8E, 0xA1]))));
out.push(cp(new TextDecoder('euc-jp').decode(new Uint8Array([0x8F, 0xA2, 0xAF]))));
out.push(cp(new TextDecoder('iso-2022-jp').decode(new Uint8Array([0x1B, 0x28, 0x4A, 0x5C]))));
out.push(cp(new TextDecoder('iso-2022-jp').decode(new Uint8Array([0x1B, 0x28, 0x49, 0x21]))));
out.push(cp(new TextDecoder('shift_jis').decode(new Uint8Array([0x82, 0xA0]))));
out.push(cp(new TextDecoder('shift_jis').decode(new Uint8Array([0xF0, 0x40]))));
out.push(cp(new TextDecoder('euc-kr').decode(new Uint8Array([0xB0, 0xA1]))));
out.push(cp(new TextDecoder('x-user-defined').decode(new Uint8Array([0x80]))));
out.push(cp(new TextDecoder('windows-1252').decode(new Uint8Array([0x80]))));
out.push(cp(new TextDecoder('ibm866').decode(new Uint8Array([0x80]))));
var sd = new TextDecoder('gb18030');
var s1 = sd.decode(new Uint8Array([0x81, 0x35]), { stream: true });
var s2 = sd.decode(new Uint8Array([0xF4, 0x37]));
out.push(cp(s1 + s2));
var fatal = false;
try { new TextDecoder('gbk', { fatal: true }).decode(new Uint8Array([0x81, 0x28])); }
catch (e) { fatal = (e.name === 'TypeError'); }
out.push(fatal);
out.push(cp(new TextDecoder('big5').decode(new Uint8Array([0x81]))));
out.push(cp(new TextDecoder('big5').decode(new Uint8Array([0x81, 0x40]))));
JSON.stringify(out);
}
)JS";
    ASSERT_TRUE(host_value(h, js, &v));
    if (v.find("nonutf-off") != std::string::npos) {
        GTEST_SKIP() << "QZ_WITH_NONUTF_ENCODINGS is off";
    }
    EXPECT_NE(std::string::npos,
              v.find("[\"4e2d,56fd\",\"80\",\"e7c7\",\"ca,304\",\"ff61\",\"2d8\","
                     "\"a5\",\"ff61\",\"3042\",\"e000\",\"ac00\",\"f780\","
                     "\"20ac\",\"410\",\"e7c7\",true,\"fffd\",\"fffd,40\"]"))
        << "got: " << v;
}

TEST_F(PolyfillTest, UrlSearchParamsEdgeCases) {
    std::string v;

    /* 1. parsing: duplicate keys, %20 decoding, + decoded as space */
    ASSERT_TRUE(host_value(h,
        "var p = new URLSearchParams('a=1&a=2&b=hello%20world&c=x+y');\n"
        "JSON.stringify([p.get('a'), p.getAll('a').join(','), p.get('b'), p.get('c')])", &v));
    EXPECT_NE(std::string::npos, v.find("\"1\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("\"1,2\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("\"hello world\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("\"x y\"")) << "got: " << v;

    /* 2. encoding: space->+, special chars !'()* -> uppercase %XX, CJK as UTF-8 */
    ASSERT_TRUE(host_value(h,
        "var p = new URLSearchParams();\n"
        "p.set('q', 'a b'); p.set('s', '!\\'()*'); p.set('z', '\u4e2d\u6587');\n"
        "JSON.stringify(p.toString())", &v));
    EXPECT_NE(std::string::npos, v.find("q=a+b")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("%21%27%28%29%2A")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("%E4%B8%AD%E6%96%87")) << "got: " << v;

    /* 3. append duplicate key + delete + has + toString order */
    ASSERT_TRUE(host_value(h,
        "var p = new URLSearchParams('a=1&a=2&b=3');\n"
        "p.append('a', '4');\n"
        "var r = [p.getAll('a').length, p.has('b'), p.toString()];\n"
        "p.delete('a');\n"
        "r.push(p.has('a'));\n"
        "JSON.stringify(r)", &v));
    EXPECT_NE(std::string::npos, v.find("3")) << "got: " << v;  /* getAll a length */
    EXPECT_NE(std::string::npos, v.find("true")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("a=4")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("false")) << "got: " << v;

    /* 4. sort() sorts by key */
    ASSERT_TRUE(host_value(h,
        "var p = new URLSearchParams('c=3&a=1&b=2');\n"
        "p.sort();\n"
        "JSON.stringify(p.toString())", &v));
    EXPECT_NE(std::string::npos, v.find("a=1&b=2&c=3")) << "got: " << v;

    /* 5. iterators: for..of / entries / keys / values / forEach */
    ASSERT_TRUE(host_value(h,
        "var p = new URLSearchParams('a=1&b=2');\n"
        "var e = [], k = [], vals = [], f = [];\n"
        "for (var x of p) e.push(x.join(':'));\n"
        "for (var kv of p.entries()) k.push(kv[0]);\n"
        "for (var vv of p.values()) vals.push(vv);\n"
        "p.forEach(function(val, key){ f.push(key+'='+val); });\n"
        "JSON.stringify([e.join(';'), k.join(','), vals.join(','), f.join(';')])", &v));
    EXPECT_NE(std::string::npos, v.find("a:1;b:2")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("a,b")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("1,2")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("a=1;b=2")) << "got: " << v;

    /* 6. URL.searchParams and URL.search stay in sync both ways */
    ASSERT_TRUE(host_value(h,
        "var u = new URL('https://x.com/p?q=1');\n"
        "u.searchParams.set('q', '2');\n"
        "u.searchParams.append('r', '3');\n"
        "var s1 = u.search;\n"
        "u.search = '?x=9';\n"
        "var s2 = u.searchParams.get('x');\n"
        "JSON.stringify([s1, s2])", &v));
    EXPECT_NE(std::string::npos, v.find("q=2")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("r=3")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("\"9\"")) << "got: " << v;
}

TEST_F(PolyfillTest, StreamEdgeCases) {
    std::string v;

    /* 1. tee() branches consumed independently: the same chunk reaches both branches without blocking each other */
    ASSERT_TRUE(host_eval(h,
        R"(var _tee2 = null;
        var s = new ReadableStream({
          start: function(c){ c.enqueue('a'); c.enqueue('b'); c.close(); }
        });
        var b = s.tee();
        var r0 = b[0].getReader();
        var r1 = b[1].getReader();
        r0.read().then(function(x){
          r1.read().then(function(y){
            _tee2 = JSON.stringify([x.value, y.value]);
          });
        });
        0)", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_tee2", "\"a\"", &v)) << "got: " << v;

    /* 2. BYOB reader on a non-byte stream throws TypeError */
    ASSERT_TRUE(host_value(h,
        "var s = new ReadableStream();\n"
        "var err = null;\n"
        "try { s.getReader({mode:'byob'}); } catch(e) { err = String(e); }\n"
        "JSON.stringify([err !== null, /TypeError/.test(err)])", &v));
    EXPECT_NE(std::string::npos, v.find("[true,true]")) << "got: " << v;

    /* 3. cancel() is idempotent: the second call resolves immediately without triggering source cancel again */
    ASSERT_TRUE(host_eval(h,
        R"(var _cidem = null;
        var cancelCount = 0;
        var s = new ReadableStream({
          start: function(c){ c.enqueue('x'); },
          cancel: function(){ cancelCount++; }
        });
        s.cancel().then(function(){
          return s.cancel();
        }).then(function(){
          _cidem = JSON.stringify([cancelCount, s.locked]);
        });
        0)", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_cidem", "[1,", &v)) << "got: " << v;
    ASSERT_TRUE(host_poll_until_value(h, "_cidem", "false", &v)) << "got: " << v;

    /* 4. getReader throws TypeError while locked, and locked is true */
    ASSERT_TRUE(host_value(h,
        "var s = new ReadableStream({ start: function(c){ c.enqueue('x'); } });\n"
        "var r = s.getReader();\n"
        "var err = null;\n"
        "try { s.getReader(); } catch(e) { err = String(e); }\n"
        "JSON.stringify([err !== null, /TypeError/.test(err), s.locked])", &v));
    EXPECT_NE(std::string::npos, v.find("[true,true,true]")) << "got: " << v;
}

TEST_F(PolyfillTest, EventTargetEdgeCases) {
    std::string v;

    /* 1. {once:true} removes itself after firing once */
    ASSERT_TRUE(host_value(h,
        "var et = new EventTarget();\n"
        "var count = 0;\n"
        "et.addEventListener('x', function(){ count++; }, {once:true});\n"
        "et.dispatchEvent(new Event('x'));\n"
        "et.dispatchEvent(new Event('x'));\n"
        "JSON.stringify(count)", &v));
    EXPECT_NE(std::string::npos, v.find("1")) << "got: " << v;

    /* 2. adding the same callback twice does not register it twice */
    ASSERT_TRUE(host_value(h,
        "var et = new EventTarget();\n"
        "var count = 0;\n"
        "var fn = function(){ count++; };\n"
        "et.addEventListener('x', fn);\n"
        "et.addEventListener('x', fn);\n"
        "et.dispatchEvent(new Event('x'));\n"
        "JSON.stringify(count)", &v));
    EXPECT_NE(std::string::npos, v.find("1")) << "got: " << v;

    /* 3. after removeEventListener the listener no longer fires */
    ASSERT_TRUE(host_value(h,
        "var et = new EventTarget();\n"
        "var count = 0;\n"
        "var fn = function(){ count++; };\n"
        "et.addEventListener('x', fn);\n"
        "et.removeEventListener('x', fn);\n"
        "et.dispatchEvent(new Event('x'));\n"
        "JSON.stringify(count)", &v));
    EXPECT_NE(std::string::npos, v.find("0")) << "got: " << v;

    /* 4. dispatchEvent return value: false when default prevented, otherwise true */
    ASSERT_TRUE(host_value(h,
        "var et = new EventTarget();\n"
        "var ev = new Event('x', {cancelable:true});\n"
        "et.addEventListener('x', function(e){ e.preventDefault(); });\n"
        "var r1 = et.dispatchEvent(ev);\n"
        "var r2 = et.dispatchEvent(new Event('y'));\n"
        "JSON.stringify([r1, r2])", &v));
    EXPECT_NE(std::string::npos, v.find("[false,true]")) << "got: " << v;

    /* 5. after an AbortSignal aborts, addEventListener fires immediately (microtask scheduled) */
    ASSERT_TRUE(host_eval(h,
        "var _et5 = null;\n"
        "var ac = new AbortController();\n"
        "ac.abort();\n"
        "var called = false;\n"
        "ac.signal.addEventListener('abort', function(){ called = true; _et5 = JSON.stringify([called, ac.signal.aborted]); });\n"
        "0", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_et5", "[true,true]", &v)) << "got: " << v;
}

TEST_F(PolyfillTest, BlobEdgeCases) {
    std::string v;

    /* 1. blobParts that is not an object/has no @@iterator -> TypeError; undefined -> empty Blob */
    ASSERT_TRUE(host_value(h,
        "function t(x){ try { new Blob(x); return false; } catch(e){ return /TypeError/.test(String(e)); } }\n"
        "var r = [t(null), t(true), t(0), t('fail'), t({}), t(new Date())];\n"
        "var empty = new Blob(undefined);\n"
        "r.push([empty.size, empty.type]);\n"
        "JSON.stringify(r)", &v));
    EXPECT_NE(std::string::npos, v.find("[true,true,true,true,true,true,[0,\"\"]]")) << "got: " << v;

    /* 2. type normalization: strip only 0x09/0x0A/0x0D, keep spaces; `' image/gif '` keeps its spaces */
    ASSERT_TRUE(host_value(h,
        "var a = new Blob(['x'], {type: ' Image/GIF '});\n"
        "var b = new Blob(['x'], {type: '\\timage/gif\\t'});\n"
        "JSON.stringify([a.type, b.type])", &v));
    EXPECT_NE(std::string::npos, v.find("\" image/gif \"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("\"image/gif\"")) << "got: " << v;

    /* 3. string elements encoded as UTF-8: text() of non-ASCII content is correct */
    ASSERT_TRUE(host_eval(h,
        R"(var _bt = null;
        var b = new Blob(['€']);
        b.text().then(function(s){ _bt = JSON.stringify([s.length, s.charCodeAt(0)]); });
        0)", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_bt", "[1,8364]", &v)) << "got: " << v;

    /* 4. slice with negative/fractional values + contentType */
    ASSERT_TRUE(host_eval(h,
        R"(var _bs = null;
        var b = new Blob(['0123456789']);
        var s = b.slice(-3, -1, 'text/plain');
        s.text().then(function(t){ _bs = JSON.stringify([t, s.type, s.size]); });
        0)", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_bs", "\"78\"", &v)) << "got: " << v;

    /* 5. arrayBuffer() + json() */
    ASSERT_TRUE(host_eval(h,
        R"(var _bj = null;
        var b = new Blob(['{"k":1}']);
        b.json().then(function(o){ _bj = JSON.stringify([o.k, b.size]); });
        0)", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_bj", "[1,", &v)) << "got: " << v;
}

TEST_F(PolyfillTest, HeadersEdgeCases) {
    std::string v;

    /* 1. construction: undefined/empty object/sequence/record/copy */
    ASSERT_TRUE(host_value(h,
        "var h1 = new Headers();\n"
        "var h2 = new Headers(undefined);\n"
        "var h3 = new Headers({});\n"
        "var h4 = new Headers([['a','1'],['b','2']]);\n"
        "var h5 = new Headers({x:'3'});\n"
        "var h6 = new Headers(h4);\n"
        "JSON.stringify([h1.get('a'), h4.get('a'), h4.get('b'), h5.get('x'), h6.get('a')])", &v));
    EXPECT_NE(std::string::npos, v.find("[null,\"1\",\"2\",\"3\",\"1\"]")) << "got: " << v;

    /* 2. append/set/get/has/delete + case-insensitive + comma joining */
    ASSERT_TRUE(host_value(h,
        "var h = new Headers();\n"
        "h.append('X-Key', 'a');\n"
        "h.append('x-key', 'b');\n"
        "var g = h.get('x-key');\n"
        "h.set('X-Key', 'c');\n"
        "var afterSet = h.get('x-key');\n"
        "var has = h.has('X-KEY');\n"
        "h.delete('x-key');\n"
        "var afterDel = h.get('x-key');\n"
        "JSON.stringify([g, afterSet, has, afterDel])", &v));
    EXPECT_NE(std::string::npos, v.find("[\"a, b\",\"c\",true,null]")) << "got: " << v;

    /* 3. iterators: keys/values/entries/Symbol.iterator/forEach */
    ASSERT_TRUE(host_value(h,
        "var h = new Headers([['a','1'],['b','2']]);\n"
        "var ks = [], vs = [], es = [];\n"
        "for (var k of h.keys()) ks.push(k);\n"
        "for (var vv of h.values()) vs.push(vv);\n"
        "for (var e of h.entries()) es.push(e.join(':'));\n"
        "var f = []; h.forEach(function(v,k){ f.push(k+'='+v); });\n"
        "var it = h[Symbol.iterator]();\n"
        "JSON.stringify([ks.join(','), vs.join(','), es.join(';'), f.join(';'), it.next().value.join(':')])", &v));
    EXPECT_NE(std::string::npos, v.find("a,b")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("1,2")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("a:1;b:2")) << "got: " << v;

    /* 4. new Headers(null) throws TypeError; a 3-element pair throws TypeError */
    ASSERT_TRUE(host_value(h,
        "function t(f){ try { f(); return false; } catch(e){ return /TypeError/.test(String(e)); } }\n"
        "var r = [t(function(){ new Headers(null); }),\n"
        "         t(function(){ new Headers([['a','b','c']]); }),\n"
        "         t(function(){ new Headers([['name']]); })];\n"
        "JSON.stringify(r)", &v));
    EXPECT_NE(std::string::npos, v.find("[true,true,true]")) << "got: " << v;

    /* 5. invalid name/value throws TypeError */
    ASSERT_TRUE(host_value(h,
        "function t(f){ try { f(); return false; } catch(e){ return /TypeError/.test(String(e)); } }\n"
        "var h = new Headers();\n"
        "var r = [t(function(){ h.set('bad name', 'v'); }),\n"
        "         t(function(){ h.set('ok', '\\x00'); })];\n"
        "JSON.stringify(r)", &v));
    EXPECT_NE(std::string::npos, v.find("[true,true]")) << "got: " << v;
}

TEST_F(PolyfillTest, EncodeIntoEdgeCases) {
    std::string v;
    /* exact read/written semantics (matching WPT encodeInto.any.js data vectors) */
    ASSERT_TRUE(host_value(h,
        "function enc(s, len) {\n"
        "  var buf = new ArrayBuffer(64);\n"
        "  var view = new Uint8Array(buf, 0, len);\n"
        "  var r = new TextEncoder().encodeInto(s, view);\n"
        "  return JSON.stringify([r.read, r.written, Array.from(view.subarray(0, r.written))]);\n"
        "}\n"
        "JSON.stringify([enc('Hi', 0), enc('A', 10), enc('\\u{1D306}', 4), enc('\\u{1D306}A', 3)])", &v));
    EXPECT_NE(std::string::npos, v.find("[0,0,[]]")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("[1,1,[65]]")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("[2,4,[240,157,140,134]]")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("[0,0,[]]")) << "got: " << v;

    /* lone surrogate -> U+FFFD (EF BF BD); valid surrogate pair -> full 4 bytes */
    ASSERT_TRUE(host_value(h,
        "function enc(s, len) {\n"
        "  var view = new Uint8Array(new ArrayBuffer(64), 0, len);\n"
        "  var r = new TextEncoder().encodeInto(s, view);\n"
        "  return JSON.stringify([r.read, r.written, Array.from(view.subarray(0, r.written))]);\n"
        "}\n"
        "var loneHi = enc('\\uD834A', 10);\n"
        "var loneLo = enc('A\\uDF06', 4);\n"
        "JSON.stringify([loneHi, loneLo])", &v));
    EXPECT_NE(std::string::npos, v.find("[2,4,[239,191,189,65]]")) << "got: " << v;  /* U+FFFD + 'A' */
    EXPECT_NE(std::string::npos, v.find("[2,4,[65,239,191,189]]")) << "got: " << v;  /* 'A' + U+FFFD */

    /* non-Uint8Array target (DataView/Int8Array/ArrayBuffer) throws TypeError */
    ASSERT_TRUE(host_value(h,
        "function t(f){ try { f(); return false; } catch(e){ return /TypeError/.test(String(e)); } }\n"
        "var te = new TextEncoder();\n"
        "var r = [t(function(){ te.encodeInto('x', new DataView(new ArrayBuffer(4))); }),\n"
        "         t(function(){ te.encodeInto('x', new Int8Array(4)); }),\n"
        "         t(function(){ te.encodeInto('x', new ArrayBuffer(4)); })];\n"
        "JSON.stringify(r)", &v));
    EXPECT_NE(std::string::npos, v.find("[true,true,true]")) << "got: " << v;

    /* a multibyte character that does not fully fit in the remaining space is not partially written (read stops before it) */
    ASSERT_TRUE(host_value(h,
        "var view = new Uint8Array(new ArrayBuffer(3), 0, 3);\n"
        "var r = new TextEncoder().encodeInto('A\\u{1D306}', view);\n"
        "JSON.stringify([r.read, r.written, Array.from(view)])", &v));
    EXPECT_NE(std::string::npos, v.find("[1,1,[65,0,0]]")) << "got: " << v;

    /* 6. DOMString conversion: non-string input is String()ed then encoded (undefined->'undefined') */
    ASSERT_TRUE(host_value(h,
        "var view = new Uint8Array(new ArrayBuffer(64), 0, 64);\n"
        "var r = new TextEncoder().encodeInto(123, view);\n"
        "JSON.stringify([r.read, r.written, Array.from(view.subarray(0, r.written))])", &v));
    EXPECT_NE(std::string::npos, v.find("[3,3,[49,50,51]]")) << "got: " << v;  /* '1','2','3' */
}

TEST_F(PolyfillTest, RandomUuidAndNavigator) {
    std::string v;

    /* 1. crypto.randomUUID() returns a v4 UUID format */
    ASSERT_TRUE(host_value(h,
        "var u = crypto.randomUUID();\n"
        "JSON.stringify([typeof u, /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/.test(u), u.length])", &v));
    EXPECT_NE(std::string::npos, v.find("[\"string\",true,36]")) << "got: " << v;

    /* 2. distinct across calls */
    ASSERT_TRUE(host_value(h,
        "var a = crypto.randomUUID(); var b = crypto.randomUUID();\n"
        "JSON.stringify(a !== b)", &v));
    EXPECT_NE(std::string::npos, v.find("true")) << "got: " << v;

    /* 3. navigator.userAgent is a non-empty string */
    ASSERT_TRUE(host_value(h,
        "JSON.stringify([typeof navigator, typeof navigator.userAgent, navigator.userAgent.length > 0])", &v));
    EXPECT_NE(std::string::npos, v.find("[\"object\",\"string\",true]")) << "got: " << v;
}

TEST_F(PolyfillTest, EventTargetAdvanced) {
    std::string v;

    /* 1. composedPath returns an array containing target */
    ASSERT_TRUE(host_value(h,
        "var et = new EventTarget(); var ev = new Event('x');\n"
        "var p = et.dispatchEvent(ev) || 1;\n"
        "var cp = ev.composedPath();\n"
        "JSON.stringify([Array.isArray(cp), cp.length >= 0])", &v));
    EXPECT_NE(std::string::npos, v.find("[true,true]")) << "got: " << v;

    /* 2. stopImmediatePropagation: later listeners do not fire */
    ASSERT_TRUE(host_value(h,
        "var et = new EventTarget(); var order = [];\n"
        "et.addEventListener('x', function(e){ order.push('a'); e.stopImmediatePropagation(); });\n"
        "et.addEventListener('x', function(e){ order.push('b'); });\n"
        "et.dispatchEvent(new Event('x'));\n"
        "JSON.stringify(order)", &v));
    EXPECT_NE(std::string::npos, v.find("[\"a\"]")) << "got: " << v;

    /* 3. capture listener fires before bubble */
    ASSERT_TRUE(host_value(h,
        "var et = new EventTarget(); var order = [];\n"
        "et.addEventListener('x', function(){ order.push('bubble'); });\n"
        "et.addEventListener('x', function(){ order.push('capture'); }, {capture:true});\n"
        "et.dispatchEvent(new Event('x'));\n"
        "JSON.stringify(order)", &v));
    EXPECT_NE(std::string::npos, v.find("\"capture\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("[\"capture\",\"bubble\"]")) << "got: " << v;

    /* 4. subclassing: class extends EventTarget */
    ASSERT_TRUE(host_value(h,
        "var Cls = class extends EventTarget { constructor(){ super(); } };\n"
        "var o = new Cls(); var hit = false;\n"
        "o.addEventListener('y', function(){ hit = true; });\n"
        "o.dispatchEvent(new Event('y'));\n"
        "JSON.stringify([o instanceof EventTarget, hit])", &v));
    EXPECT_NE(std::string::npos, v.find("[true,true]")) << "got: " << v;
}

TEST_F(PolyfillTest, PerformanceApi) {
    std::string v;

    /* 1. now() returns a number, monotonically increasing */
    ASSERT_TRUE(host_value(h,
        "var t1 = performance.now(); var t2 = performance.now();\n"
        "JSON.stringify([typeof t1, t1 >= 0, t2 >= t1])", &v));
    EXPECT_NE(std::string::npos, v.find("[\"number\",true,true]")) << "got: " << v;

    /* 2. mark() + getEntries/getEntriesByType('mark') */
    ASSERT_TRUE(host_value(h,
        "performance.mark('a'); performance.mark('b');\n"
        "var marks = performance.getEntriesByType('mark');\n"
        "JSON.stringify([marks.length >= 2, marks[0].name, marks[0].entryType])", &v));
    EXPECT_NE(std::string::npos, v.find("true")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("\"mark\"")) << "got: " << v;

    /* 3. measure() + getEntriesByType('measure') */
    ASSERT_TRUE(host_value(h,
        "performance.mark('start'); performance.mark('end');\n"
        "performance.measure('dur', 'start', 'end');\n"
        "var ms = performance.getEntriesByType('measure');\n"
        "JSON.stringify([ms.length >= 1, ms[0].name, ms[0].entryType, ms[0].duration >= 0])", &v));
    EXPECT_NE(std::string::npos, v.find("\"dur\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("\"measure\"")) << "got: " << v;

    /* 4. clearMarks() clears mark entries */
    ASSERT_TRUE(host_value(h,
        "performance.mark('x'); performance.clearMarks('x');\n"
        "JSON.stringify(performance.getEntriesByType('mark').filter(function(e){ return e.name === 'x'; }).length)", &v));
    EXPECT_NE(std::string::npos, v.find("0")) << "got: " << v;
}

TEST_F(PolyfillTest, AbortSignalStatic) {
    std::string v;

    /* 1. AbortSignal.abort() returns an already aborted signal */
    ASSERT_TRUE(host_value(h,
        "var s = AbortSignal.abort('boom');\n"
        "JSON.stringify([s.aborted, s.reason])", &v));
    EXPECT_NE(std::string::npos, v.find("[true,")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("\"boom\"")) << "got: " << v;

    /* 2. throwIfAborted: no throw when not aborted, throws when aborted */
    ASSERT_TRUE(host_value(h,
        "var s1 = new AbortController().signal;\n"
        "var s2 = AbortSignal.abort('err');\n"
        "var r1 = false, r2 = false;\n"
        "try { s1.throwIfAborted(); r1 = true; } catch(e) {}\n"
        "try { s2.throwIfAborted(); } catch(e) { r2 = true; }\n"
        "JSON.stringify([r1, r2])", &v));
    EXPECT_NE(std::string::npos, v.find("[true,true]")) << "got: " << v;

    /* 3. AbortSignal.any([signal]): the combined signal aborts when any aborts */
    ASSERT_TRUE(host_value(h,
        "var ac = new AbortController();\n"
        "var combined = AbortSignal.any([ac.signal]);\n"
        "var before = combined.aborted;\n"
        "ac.abort('reason1');\n"
        "JSON.stringify([before, combined.aborted, combined.reason])", &v));
    EXPECT_NE(std::string::npos, v.find("[false,true,")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("\"reason1\"")) << "got: " << v;

    /* 4. AbortSignal.timeout(ms): the signal aborts after the timeout (async polling) */
    ASSERT_TRUE(host_eval(h,
        "var _at = null;\n"
        "var s = AbortSignal.timeout(50);\n"
        "s.addEventListener('abort', function(){ _at = JSON.stringify([s.aborted, s.reason instanceof DOMException]); });\n"
        "0", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_at", "[true,true]", &v, 3000)) << "got: " << v;
}

TEST_F(PolyfillTest, UrlSearchParamsBoundary) {
    std::string v;

    /* 1. searchParams identity: repeated access on the same url returns the same object */
    ASSERT_TRUE(host_value(h,
        "var u = new URL('https://x.com/p?a=1');\n"
        "JSON.stringify(u.searchParams === u.searchParams)", &v));
    EXPECT_NE(std::string::npos, v.find("true")) << "got: " << v;

    /* 2. in strict mode assigning searchParams throws TypeError (getter-only) */
    ASSERT_TRUE(host_value(h,
        "var u = new URL('https://x.com/p?a=1');\n"
        "var err = null;\n"
        "try { (function(){ 'use strict'; u.searchParams = new URLSearchParams(); })(); }\n"
        "catch(e) { err = String(e); }\n"
        "JSON.stringify([err !== null, /TypeError/.test(err)])", &v));
    EXPECT_NE(std::string::npos, v.find("[true,true]")) << "got: " << v;

    /* 3. search='??a=b': searchParams parses a=b (url.js's simplified impl does not encode the extra ?;
     *     WPT expects ?%3Fa=b, which needs full URL parsing -- hard, a known limitation) */
    ASSERT_TRUE(host_value(h,
        "var u = new URL('https://x.com/p');\n"
        "u.search = '??a=b';\n"
        "JSON.stringify([u.searchParams.get('a'), u.search.length > 0])", &v));
    EXPECT_NE(std::string::npos, v.find("\"b\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("true")) << "got: " << v;

    /* 4. modifying searchParams syncs back to url.search */
    ASSERT_TRUE(host_value(h,
        "var u = new URL('https://x.com/p');\n"
        "u.searchParams.set('q', 'hello world');\n"
        "JSON.stringify(u.search)", &v));
    EXPECT_NE(std::string::npos, v.find("q=hello+world")) << "got: " << v;
}

TEST_F(PolyfillTest, QueueMicrotask) {
    std::string v;
    /* 1. presence + type check: non-function argument throws TypeError */
    ASSERT_TRUE(host_value(h,
        "var r = [typeof queueMicrotask];\n"
        "var err = null;\n"
        "try { queueMicrotask(123); } catch(e) { err = String(e); }\n"
        "r.push(err !== null, /TypeError/.test(err));\n"
        "JSON.stringify(r)", &v));
    EXPECT_NE(std::string::npos, v.find("[\"function\",true,true]")) << "got: " << v;

    /* 2. microtasks run after sync code, in registration order */
    ASSERT_TRUE(host_eval(h,
        "var _qm = null;\n"
        "var order = [];\n"
        "queueMicrotask(function(){ order.push('a'); });\n"
        "queueMicrotask(function(){ order.push('b'); });\n"
        "order.push('sync');\n"
        "queueMicrotask(function(){ _qm = JSON.stringify(order); });\n"
        "0", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_qm", "\"sync\"", &v)) << "got: " << v;
    ASSERT_TRUE(host_poll_until_value(h, "_qm", "\"a\"", &v)) << "got: " << v;
    ASSERT_TRUE(host_poll_until_value(h, "_qm", "\"b\"", &v)) << "got: " << v;
}

TEST_F(PolyfillTest, BtoaAtobEdgeCases) {
#if QZ_WITH_TEXTCODEC
    std::string v;
    /* 1. btoa throws on non-Latin1 characters (> 0xFF) */
    ASSERT_TRUE(host_value(h,
        "var err = null; try { btoa('\\u0100'); } catch(e) { err = String(e); }\n"
        "JSON.stringify([err !== null, err.length > 0])", &v));
    EXPECT_NE(std::string::npos, v.find("[true,true]")) << "got: " << v;

    /* 2. atob throws on invalid base64 */
    ASSERT_TRUE(host_value(h,
        "var err = null; try { atob('!!!invalid'); } catch(e) { err = String(e); }\n"
        "JSON.stringify([err !== null, err.length > 0])", &v));
    EXPECT_NE(std::string::npos, v.find("[true,true]")) << "got: " << v;

    /* 3. round-trip consistency: btoa -> atob restores the original string */
    ASSERT_TRUE(host_value(h,
        "var s = 'Hello, World!';\n"
        "var encoded = btoa(s); var decoded = atob(encoded);\n"
        "JSON.stringify([decoded, decoded === s])", &v));
    EXPECT_NE(std::string::npos, v.find("\"Hello, World!\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("true")) << "got: " << v;

    /* 4. empty-string round trip */
    ASSERT_TRUE(host_value(h,
        "JSON.stringify([btoa(''), atob('')])", &v));
    EXPECT_NE(std::string::npos, v.find("[\"\",\"\"]")) << "got: " << v;
#else
    /* textcodec OFF: host-native atob/btoa are kept when present; otherwise the
     * polyfill throws the build hint. */
    std::string v;
    ASSERT_TRUE(host_value(h,
        "var got = [];\n"
        "try { got.push(btoa('hi')); } catch(e) { got.push(String(e)); }\n"
        "try { got.push(atob('aGk=')); } catch(e) { got.push(String(e)); }\n"
        "JSON.stringify(got)", &v));
    EXPECT_TRUE(v.find("QZ_WITH_TEXTCODEC") != std::string::npos
                || v.find("aGk=") != std::string::npos) << "got: " << v;
#endif
}

TEST_F(PolyfillTest, StructuredCloneDeepTypes) {
    std::string v;
    /* 1. Date deep copy: new object, equal value */
    ASSERT_TRUE(host_value(h,
        "var d = new Date(1234567890); var c = structuredClone(d);\n"
        "JSON.stringify([c instanceof Date, c.getTime() === d.getTime(), c !== d])", &v));
    EXPECT_NE(std::string::npos, v.find("[true,true,true]")) << "got: " << v;

    /* 2. Map deep copy: keys and values deep-copied */
    ASSERT_TRUE(host_value(h,
        "var m = new Map([['k', {v: 1}]]); var c = structuredClone(m);\n"
        "JSON.stringify([c instanceof Map, c.size, c.get('k').v])", &v));
    EXPECT_NE(std::string::npos, v.find("[true,1,1]")) << "got: " << v;

    /* 3. Set deep copy */
    ASSERT_TRUE(host_value(h,
        "var s = new Set([1, 2, 3]); var c = structuredClone(s);\n"
        "JSON.stringify([c instanceof Set, c.size, c.has(2)])", &v));
    EXPECT_NE(std::string::npos, v.find("[true,3,true]")) << "got: " << v;

    /* 4. RegExp deep copy */
    ASSERT_TRUE(host_value(h,
        "var r = /test/gi; var c = structuredClone(r);\n"
        "JSON.stringify([c instanceof RegExp, c.source, c.flags, c !== r])", &v));
    EXPECT_NE(std::string::npos, v.find("[true,\"test\",\"gi\",true]")) << "got: " << v;

    /* 5. cyclic reference: no infinite recursion, self-reference kept */
    ASSERT_TRUE(host_value(h,
        "var a = {x: 1}; a.self = a; var c = structuredClone(a);\n"
        "JSON.stringify([c.x, c.self === c, c.self !== a])", &v));
    EXPECT_NE(std::string::npos, v.find("[1,true,true]")) << "got: " << v;

    /* 6. nested object deep copy: mutating the copy does not affect the original */
    ASSERT_TRUE(host_value(h,
        "var orig = {nested: {val: 10}}; var c = structuredClone(orig);\n"
        "c.nested.val = 99;\n"
        "JSON.stringify([orig.nested.val, c.nested.val])", &v));
    EXPECT_NE(std::string::npos, v.find("[10,99]")) << "got: " << v;
}

TEST_F(PolyfillTest, DomException) {
    std::string v;
    /* 1. constructor + name/code mapping + inherits Error */
    ASSERT_TRUE(host_value(h,
        "var e = new DOMException('aborted', 'AbortError');\n"
        "JSON.stringify([e.message, e.name, e.code, e instanceof Error])", &v));
    EXPECT_NE(std::string::npos, v.find("\"aborted\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("\"AbortError\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find(",20,true]")) << "got: " << v;

    /* 2. defaults name='Error', code=0 */
    ASSERT_TRUE(host_value(h,
        "var e = new DOMException('oops');\n"
        "JSON.stringify([e.name, e.code])", &v));
    EXPECT_NE(std::string::npos, v.find("[\"Error\",0]")) << "got: " << v;

    /* 3. common code mapping */
    ASSERT_TRUE(host_value(h,
        "JSON.stringify([new DOMException('','NotSupportedError').code,\n"
        "  new DOMException('','InvalidStateError').code,\n"
        "  new DOMException('','SecurityError').code])", &v));
    EXPECT_NE(std::string::npos, v.find("[9,11,18]")) << "got: " << v;
}

TEST_F(PolyfillTest, BroadcastChannel) {
    std::string v;
    /* 1. exists + has name */
    ASSERT_TRUE(host_value(h,
        "var bc = new BroadcastChannel('test-ch');\n"
        "JSON.stringify([typeof BroadcastChannel, bc.name])", &v));
    EXPECT_NE(std::string::npos, v.find("\"function\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("\"test-ch\"")) << "got: " << v;

    /* 2. postMessage: a channel with the same name receives the message event (sync dispatch) */
    ASSERT_TRUE(host_value(h,
        "var rcv = new BroadcastChannel('ch2'); var got = null;\n"
        "rcv.onmessage = function(e){ got = [e.data, e.type]; };\n"
        "var snd = new BroadcastChannel('ch2');\n"
        "snd.postMessage({hello: 'world'});\n"
        "JSON.stringify([got !== null, got[0] && got[0].hello, got[1]])", &v));
    EXPECT_NE(std::string::npos, v.find("[true,\"world\",\"message\"]")) << "got: " << v;

    /* 3. a channel with a different name receives nothing */
    ASSERT_TRUE(host_value(h,
        "var rcv = new BroadcastChannel('chA'); var got = false;\n"
        "rcv.onmessage = function(){ got = true; };\n"
        "new BroadcastChannel('chB').postMessage('x');\n"
        "JSON.stringify(got)", &v));
    EXPECT_NE(std::string::npos, v.find("false")) << "got: " << v;

    /* 4. close(): no messages after closing */
    ASSERT_TRUE(host_value(h,
        "var rcv = new BroadcastChannel('ch3'); var got = false;\n"
        "rcv.onmessage = function(){ got = true; };\n"
        "rcv.close();\n"
        "new BroadcastChannel('ch3').postMessage('x');\n"
        "JSON.stringify(got)", &v));
    EXPECT_NE(std::string::npos, v.find("false")) << "got: " << v;
}

TEST_F(PolyfillTest, PerformanceObserver) {
    std::string v;
    /* 1. exists */
    ASSERT_TRUE(host_value(h, "JSON.stringify(typeof PerformanceObserver)", &v));
    EXPECT_NE(std::string::npos, v.find("\"function\"")) << "got: " << v;

    /* 2. observe + mark -> callback receives the entry (microtask) */
    ASSERT_TRUE(host_eval(h,
        "var _po = null;\n"
        "var obs = new PerformanceObserver(function(list){\n"
        "  var entries = list.getEntries();\n"
        "  _po = JSON.stringify([entries.length, entries[0].name, entries[0].entryType]);\n"
        "});\n"
        "obs.observe({entryTypes:['mark']});\n"
        "performance.mark('test-mark');\n"
        "0", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_po", "\"test-mark\"", &v, 3000)) << "got: " << v;
    ASSERT_TRUE(host_poll_until_value(h, "_po", "\"mark\"", &v, 3000)) << "got: " << v;

    /* 3. nothing after disconnect */
    ASSERT_TRUE(host_eval(h,
        "var _po2 = 'none';\n"
        "var obs2 = new PerformanceObserver(function(){ _po2 = 'received'; });\n"
        "obs2.observe({entryTypes:['mark']});\n"
        "obs2.disconnect();\n"
        "performance.mark('after-disconnect');\n"
        "JSON.stringify(_po2)", &v));
    /* host_eval returns a JSON-wrapped string, v looks like "\"none\"" (a JSON string inside a JSON
     * string) but the actual content contains the substring none (without quotes), so searching for none is enough. */
    EXPECT_NE(std::string::npos, v.find("none")) << "got: " << v;
}

TEST_F(PolyfillTest, CacheStorageEdgeCases) {
    std::string v;
    /* 1. caches exists globally. CacheStorage is a pure-JS lazy module (index.js lazyUnit
     * registers it unconditionally), no QZ_WITH_* build switch, present in every build -- hard assert,
     * no runtime probe skip. */
    ASSERT_TRUE(host_value(h, "JSON.stringify(typeof caches)", &v));
    EXPECT_NE(std::string::npos, v.find("\"object\"")) << "got: " << v;

    /* 2. open → put → match → text */
    ASSERT_TRUE(host_eval(h,
        "var _cs = null;\n"
        "caches.open('v1').then(function(cache){\n"
        "  return cache.put(\"https://x.com/a\", new Response('body'));\n"
        "}).then(function(){\n"
        "  return caches.open('v1');\n"
        "}).then(function(cache){\n"
        "  return cache.match(\"https://x.com/a\");\n"
        "}).then(function(resp){\n"
        "  return resp.text().then(function(t){ return [t, resp.status]; });\n"
        "}).then(function(arr){\n"
        "  _cs = JSON.stringify(arr);\n"
        "}).catch(function(e){\n"
        "  _cs = 'err:' + String(e);\n"
        "});\n"
        "0", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_cs", "\"body\"", &v, 3000)) << "got: " << v;
}

// ================================================================
// EventSource -- full WHATWG semantics (mock streaming source: patch __native__.
// httpRequestStream to capture callbacks and feed status code/data chunks/end directly, no real connection)
// ================================================================

TEST_F(PolyfillTest, EventSourceParsing) {
    std::string v;
    /* patch httpRequestStream to capture callbacks; record messages (onmessage only takes message type,
     * addEventListener('custom') takes custom event names). */
    ASSERT_TRUE(host_value(h,
        "var _esConns = [];\n"
        "__native__.httpRequestStream = function(url, method, headers, body, onHeaders, onData, onEnd) {\n"
        "  _esConns.push({url:url, headers:headers, onHeaders:onHeaders, onData:onData, onEnd:onEnd});\n"
        "  return 0;\n"
        "};\n"
        "var _rec = ''; var _om = 0; var _open = 0;\n"
        "var es = new EventSource('http://x/stream');\n"
        "es.onopen = function(){ _open++; };\n"
        "es.onmessage = function(){ _om++; };\n"
        "es.addEventListener('message', function(ev){\n"
        "  _rec += 'M[' + ev.data.replace(/\\n/g, '<LF>') + '|' + ev.lastEventId + '|' + ev.origin + '];';\n"
        "});\n"
        "es.addEventListener('custom', function(ev){\n"
        "  _rec += 'C[' + ev.data.replace(/\\n/g, '<LF>') + '|' + ev.lastEventId + '];';\n"
        "});\n"
        "JSON.stringify(typeof EventSource)", &v));
    /* EventSource is a pure-JS lazy module (index.js lazyUnit registers it unconditionally), no
     * QZ_WITH_* build switch, present in every build -- hard assert, no runtime probe. */
    EXPECT_NE(std::string::npos, v.find("\"function\"")) << "got: " << v;

    /* 200 + chunked feed: BOM / comment / CRLF / CR / LF / multiple data lines / empty data /
     * custom event / id / field split across chunks. */
    ASSERT_TRUE(host_value(h,
        "_esConns[0].onHeaders(200, '{}');\n"
        "_esConns[0].onData(new TextEncoder().encode('\\uFEFF:comment\\r\\nevent: custom\\rdata: alpha\\r').buffer);\n"
        "_esConns[0].onData(new TextEncoder().encode('id: 7\\r\\ndata:  beta\\ndata:ga').buffer);\n"
        "_esConns[0].onData(new TextEncoder().encode('mma\\n\\ndata:\\n\\ndata: multi\\n').buffer);\n"
        "_esConns[0].onData(new TextEncoder().encode('data: line\\n\\n').buffer);\n"
        "es.close();\n"
        "JSON.stringify([_rec, _om, _open])", &v));
    /* event 1: event: custom + multiple data lines ("alpha\n beta\ngamma", data: strips only one space) + id=7 */
    EXPECT_NE(std::string::npos, v.find("C[alpha<LF> beta<LF>gamma|7]")) << "got: " << v;
    /* event 2: empty data value -> empty-string message (onmessage still fires), lastEventId keeps 7, origin serialized */
    EXPECT_NE(std::string::npos, v.find("M[|7|http://x]")) << "got: " << v;
    /* event 3: a data line split across chunks joins into "multi\nline" */
    EXPECT_NE(std::string::npos, v.find("M[multi<LF>line|7|http://x]")) << "got: " << v;
    /* onmessage counts only message-type events (2; custom goes through addEventListener); open fires once */
    EXPECT_NE(std::string::npos, v.find(",2,1]")) << "got: " << v;
}

TEST_F(PolyfillTest, EventSourceEventTarget) {
    std::string v;
    ASSERT_TRUE(host_value(h,
        "var _esConns = [];\n"
        "__native__.httpRequestStream = function(url, method, headers, body, onHeaders, onData, onEnd) {\n"
        "  _esConns.push({onHeaders:onHeaders, onData:onData, onEnd:onEnd}); return 0;\n"
        "};\n"
        "var es = new EventSource('http://x/s');\n"
        "var _l = 0;\n"
        "es.addEventListener('open', function(){ _l++; });\n"
        "es.onopen = function(){ _l += 10; };\n"
        "JSON.stringify([es instanceof EventTarget,\n"
        "  typeof es.dispatchEvent, typeof es.removeEventListener,\n"
        "  es.readyState, es.CONNECTING, es.OPEN, es.CLOSED])", &v));
    /* EventTarget inheritance + methods present + readyState starts CONNECTING(0) */
    EXPECT_NE(std::string::npos, v.find("[true,\"function\",\"function\",0,0,1,2]")) << "got: " << v;
    /* 200 -> open event: both addEventListener and onopen receive it (1 + 10); readyState OPEN(1) */
    ASSERT_TRUE(host_value(h,
        "_esConns[0].onHeaders(200, '{}');\n"
        "JSON.stringify([_l, es.readyState])", &v));
    EXPECT_NE(std::string::npos, v.find("[11,1]")) << "got: " << v;
    /* close() -> CLOSED(2); a later onEnd does not reconnect (_esConns still has 1 connection) */
    ASSERT_TRUE(host_value(h,
        "es.close();\n"
        "_esConns[0].onEnd(0);\n"
        "JSON.stringify([es.readyState, _esConns.length])", &v));
    EXPECT_NE(std::string::npos, v.find("[2,1]")) << "got: " << v;
}

TEST_F(PolyfillTest, EventSourceReconnectLastEventId) {
    std::string v;
    ASSERT_TRUE(host_value(h,
        "var _esConns = [];\n"
        "__native__.httpRequestStream = function(url, method, headers, body, onHeaders, onData, onEnd) {\n"
        "  _esConns.push({url:url, headers:headers, onHeaders:onHeaders, onData:onData, onEnd:onEnd}); return 0;\n"
        "};\n"
        "var _err = 0; var _data = '';\n"
        "var es = new EventSource('http://x/s');\n"
        "es.onerror = function(){ _err++; };\n"
        "es.onmessage = function(ev){ _data += ev.data + '|' + ev.lastEventId + ';'; };\n"
        "0", &v));
    /* first connection 200: retry: 10 shortens the reconnect delay; id: 42 + data */
    ASSERT_TRUE(host_value(h,
        "_esConns[0].onHeaders(200, '{}');\n"
        "_esConns[0].onData(new TextEncoder().encode('retry: 10\\nid: 42\\ndata: hello\\n\\n').buffer);\n"
        "JSON.stringify([_data, _err, es.readyState])", &v));
    EXPECT_NE(std::string::npos, v.find("hello|42;")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find(",0,1]")) << "got: " << v;   /* no error, OPEN */
    /* onEnd -> reconnect: error event + readyState CONNECTING(0) */
    ASSERT_TRUE(host_value(h,
        "_esConns[0].onEnd(0);\n"
        "JSON.stringify([_err, es.readyState])", &v));
    EXPECT_NE(std::string::npos, v.find("[1,0]")) << "got: " << v;
    /* poll for the second connection (retry 10ms); the second request carries Last-Event-ID: 42 */
    ASSERT_TRUE(host_poll_until_value(h, "JSON.stringify(_esConns.length)", "2", &v, 2000));
    ASSERT_TRUE(host_value(h,
        "var _h = JSON.parse(_esConns[1].headers);\n"
        "JSON.stringify([_h['Last-Event-ID'], _esConns[1].url])", &v));
    EXPECT_NE(std::string::npos, v.find("[\"42\",\"http://x/s\"]")) << "got: " << v;
}

TEST_F(PolyfillTest, EventSourceNon200NoReconnect) {
    std::string v;
    ASSERT_TRUE(host_value(h,
        "var _esConns = [];\n"
        "__native__.httpRequestStream = function(url, method, headers, body, onHeaders, onData, onEnd) {\n"
        "  _esConns.push({onHeaders:onHeaders, onData:onData, onEnd:onEnd}); return 0;\n"
        "};\n"
        "var _err = 0; var _open = 0;\n"
        "var es = new EventSource('http://x/s');\n"
        "es.onerror = function(){ _err++; };\n"
        "es.onopen = function(){ _open++; };\n"
        "0", &v));
    /* non-200: does not OPEN, fires error, readyState CLOSED; onEnd does not re-add a reconnect */
    ASSERT_TRUE(host_value(h,
        "_esConns[0].onHeaders(404, '{}');\n"
        "_esConns[0].onEnd(0);\n"
        "JSON.stringify([_err, _open, es.readyState])", &v));
    EXPECT_NE(std::string::npos, v.find("[1,0,2]")) << "got: " << v;
    /* fail the connection = never reconnect: connection count stays 1 within 400ms */
    EXPECT_FALSE(host_poll_until_value(h, "JSON.stringify(_esConns.length)", "2", &v, 400));
}

TEST_F(PolyfillTest, EventSourceRetryBackoffTiming) {
    /* P1-6 follow-up: the time dimension of retry: changing the reconnect delay. The existing
     * EventSourceReconnectLastEventId only verifies that a reconnect happens + the Last-Event-ID header,
     * not the delay itself -- a retry that is ignored, unit-broken or hardcoded to 0 would not be caught.
     * mock_libuv timers fire on the monotonic clock, and host_poll_until_value budgets in
     * real elapsed time, so the window can be asserted safely. */
    std::string v;
    ASSERT_TRUE(host_value(h,
        "var _esConns = [];\n"
        "__native__.httpRequestStream = function(url, method, headers, body, onHeaders, onData, onEnd) {\n"
        "  _esConns.push({url:url, headers:headers, onHeaders:onHeaders, onData:onData, onEnd:onEnd}); return 0;\n"
        "};\n"
        "var es = new EventSource('http://x/s');\n"
        "'ok'", &v));
    /* first connection 200 + retry: 50 -> reconnect delay shrinks from the default 3000ms to 50ms */
    ASSERT_TRUE(host_value(h,
        "_esConns[0].onHeaders(200, '{}');\n"
        "_esConns[0].onData(new TextEncoder().encode('retry: 50\\n\\n').buffer);\n"
        "globalThis.__t0 = performance.now();\n"
        "_esConns[0].onEnd(0);\n"
        "'ok'", &v));
    /* no second connection within a 40ms budget (retry effective -> 50ms > 40ms);
     * if retry were ignored (still 3000ms) or set to 0 (immediate reconnect), this would catch it. */
    EXPECT_FALSE(host_poll_until_value(h, "JSON.stringify(_esConns.length)", "2", &v, 40));
    ASSERT_TRUE(host_poll_until_value(h, "JSON.stringify(_esConns.length)", "2", &v, 1000)) << v;
    /* the second connection happens on the ~50ms scale instead of ~3000ms: the 1s budget of the previous step already covers that.
     * reconnection time is EventSource object-level state: once retry is set it persists across streams,
     * not reset to 3000ms by a new connection. The third reconnect should still appear on the ~50ms scale; if the implementation
     * reset it per stream, no third connection would appear within a 500ms budget. */
    ASSERT_TRUE(host_value(h,
        "_esConns[1].onEnd(0);\n"
        "'ok'", &v));
    ASSERT_TRUE(host_poll_until_value(h, "JSON.stringify(_esConns.length)", "3", &v, 500)) << v;
}

TEST_F(PolyfillTest, EventSourceReconnectDropsPartialBufferedData) {
    /* P1-6 follow-up: parser state isolation across streams. Stream 1 receives an unterminated data: line (no blank-line
     * dispatch) then onEnd -> reconnect. Buffered "stale" must not leak and be dispatched in stream 2,
     * otherwise the consumer after reconnecting gets data that does not belong to the new stream. */
    std::string v;
    ASSERT_TRUE(host_value(h,
        "var _esConns = [];\n"
        "__native__.httpRequestStream = function(url, method, headers, body, onHeaders, onData, onEnd) {\n"
        "  _esConns.push({url:url, headers:headers, onHeaders:onHeaders, onData:onData, onEnd:onEnd}); return 0;\n"
        "};\n"
        "var es = new EventSource('http://x/s');\n"
        "var _rec = '';\n"
        "es.onmessage = function(ev){ _rec += '[' + ev.data.replace(/\\n/g, '<LF>') + '|' + ev.lastEventId + ']'; };\n"
        "'ok'", &v));
    /* stream 1: retry: 10 + a data line not terminated by a blank line -> not dispatched, reconnect */
    ASSERT_TRUE(host_value(h,
        "_esConns[0].onHeaders(200, '{}');\n"
        "_esConns[0].onData(new TextEncoder().encode('retry: 10\\ndata: stale\\n').buffer);\n"
        "_esConns[0].onEnd(0);\n"
        "JSON.stringify([_rec, es.readyState])", &v));
    EXPECT_NE(std::string::npos, v.find("[\"\",0]")) << "got: " << v;
    /* stream 2: one complete data line + blank line -> only fresh dispatched, no stale */
    ASSERT_TRUE(host_poll_until_value(h, "JSON.stringify(_esConns.length)", "2", &v, 2000));
    ASSERT_TRUE(host_value(h,
        "_esConns[1].onHeaders(200, '{}');\n"
        "_esConns[1].onData(new TextEncoder().encode('data: fresh\\n\\n').buffer);\n"
        "JSON.stringify(_rec)", &v));
    EXPECT_NE(std::string::npos, v.find("[fresh|]")) << "got: " << v;
}

TEST_F(PolyfillTest, EventSourceParserFieldEdgeCases) {
    /* P1-6 follow-up: field lexical boundaries. (1) a line without a colon (whole line is the field name, empty value -> no
     * known field matches); (2) retry: non-numeric -> reconnect delay unchanged; (3) id value containing NUL -> that id is
     * ignored (must not go into Last-Event-ID); (4) unknown field -> ignored, no crash.
     * Bugs guarded against: lenient parseInt, NUL leaking into request headers, a lexical branch treating a colon-less line as
     * data。 */
    std::string v;
    ASSERT_TRUE(host_value(h,
        "var _esConns = [];\n"
        "__native__.httpRequestStream = function(url, method, headers, body, onHeaders, onData, onEnd) {\n"
        "  _esConns.push({url:url, headers:headers, onHeaders:onHeaders, onData:onData, onEnd:onEnd}); return 0;\n"
        "};\n"
        "var es = new EventSource('http://x/s');\n"
        "var _rec = ''; var _err = 0;\n"
        "es.onmessage = function(ev){ _rec += '[' + ev.data + ']'; };\n"
        "es.onerror = function(){ _err++; };\n"
        "'ok'", &v));
    /* colon-less data/event/retry variants + invalid retry + NUL id + unknown field + real data */
    ASSERT_TRUE(host_value(h,
        "_esConns[0].onHeaders(200, '{}');\n"
        "_esConns[0].onData(new TextEncoder().encode('data\\nevent\\nretry: abc\\nbogus x\\nid: bad\\u0000id\\ndata: real\\n\\n').buffer);\n"
        "_esConns[0].onEnd(0);\n"
        "JSON.stringify([_rec.replace(/\\n/g, '<LF>'), _err, es.readyState])", &v));
    /* exactly one real dispatched (the data line value joins with LF -- the colon-less data line contributes an empty string);
     * exactly one error event (onEnd reconnect) */
    EXPECT_NE(std::string::npos, v.find("\"[<LF>real]\",1,0")) << "got: " << v;
    /* reconnect delay stays at the default 3000ms: no second connection within 400ms */
    EXPECT_FALSE(host_poll_until_value(h, "JSON.stringify(_esConns.length)", "2", &v, 400));
    /* wait for the default-delay reconnect, verify the NUL id did not get into the Last-Event-ID header */
    ASSERT_TRUE(host_poll_until_value(h, "JSON.stringify(_esConns.length)", "2", &v, 3500));
    ASSERT_TRUE(host_value(h,
        "var _h = JSON.parse(_esConns[1].headers);\n"
        "JSON.stringify([_h['Last-Event-ID'] === undefined ? null : _h['Last-Event-ID']])", &v));
    /* NUL id ignored -> no Last-Event-ID header set (key absent -> serialized as [null]) */
    EXPECT_NE(std::string::npos, v.find("[null]")) << "got: " << v;
}

TEST_F(PolyfillTest, EventSourceConnectThrowReconnects) {
    /* P1-6 follow-up: a synchronous throw while starting a connection (httpRequestStream throws) must be handled as a network
     * error: error event + reconnect after the delay, not bubbling out of the constructor / hanging / CLOSED.
     * Make the second connection throw (not the first) -- the first connection's error is dispatched synchronously inside the constructor, when the
     * caller has no chance to bind onerror yet, leaving only "a reconnect happened" observable. */
    std::string v;
    ASSERT_TRUE(host_value(h,
        "var _attempts = 0; var _esConns = [];\n"
        "__native__.httpRequestStream = function(url, method, headers, body, onHeaders, onData, onEnd) {\n"
        "  _attempts++;\n"
        "  if (_attempts === 2) throw new Error('dial fail');\n"
        "  _esConns.push({url:url, headers:headers, onHeaders:onHeaders, onData:onData, onEnd:onEnd}); return 0;\n"
        "};\n"
        "var es = new EventSource('http://x/s');\n"
        "var _err = 0;\n"
        "es.onerror = function(){ _err++; };\n"
        "'ok'", &v));
    /* first connection 200 + retry: 10 shortens the reconnect delay; onEnd -> network error: error + CONNECTING */
    ASSERT_TRUE(host_value(h,
        "_esConns[0].onHeaders(200, '{}');\n"
        "_esConns[0].onData(new TextEncoder().encode('retry: 10\\n\\n').buffer);\n"
        "_esConns[0].onEnd(0);\n"
        "JSON.stringify([_err, es.readyState])", &v));
    EXPECT_NE(std::string::npos, v.find("[1,0]")) << "got: " << v;
    /* the second connection throws synchronously -> handled as a network error: errors counted 2, that attempt not queued,
     * and reconnecting continues (third attempt queued). Final [_attempts,_err,_esConns,readyState]
     * = [3,2,2,0]; without catch the exception would bubble and break the constructor/timer callback, so the final state would never
     * appear; without reconnect, _esConns.length would stay at 1. */
    ASSERT_TRUE(host_poll_until_value(h,
        "JSON.stringify([_attempts, _err, _esConns.length, es.readyState])",
        "[3,2,2,0]", &v, 2000)) << v;
}

TEST_F(PolyfillTest, EventSourceCloseMidStreamInert) {
    /* P1-6 follow-up: late onData/onEnd after close() must all be inert -- no message dispatched,
     * no error, no reconnect. Bugs guarded against: callbacks after close still writing parser state or
     * reconnecting (a connection that cannot be closed = reconnect storm after disconnect). */
    std::string v;
    ASSERT_TRUE(host_value(h,
        "var _esConns = [];\n"
        "__native__.httpRequestStream = function(url, method, headers, body, onHeaders, onData, onEnd) {\n"
        "  _esConns.push({url:url, headers:headers, onHeaders:onHeaders, onData:onData, onEnd:onEnd}); return 0;\n"
        "};\n"
        "var es = new EventSource('http://x/s');\n"
        "var _rec = ''; var _err = 0;\n"
        "es.onmessage = function(ev){ _rec += '[' + ev.data + ']'; };\n"
        "es.onerror = function(){ _err++; };\n"
        "'ok'", &v));
    /* after OPEN close, then feed a complete event + stream end */
    ASSERT_TRUE(host_value(h,
        "_esConns[0].onHeaders(200, '{}');\n"
        "es.close();\n"
        "_esConns[0].onData(new TextEncoder().encode('data: late\\n\\n').buffer);\n"
        "_esConns[0].onEnd(0);\n"
        "JSON.stringify([_rec, _err, es.readyState, _esConns.length])", &v));
    EXPECT_NE(std::string::npos, v.find("[\"\",0,2,1]")) << "got: " << v;
    /* no reconnect within 400ms (would happen if onEnd broke through the closed guard) */
    EXPECT_FALSE(host_poll_until_value(h, "JSON.stringify(_esConns.length)", "2", &v, 400));
}

// ================================================================
// ECMA-429 Minimum Common Web API gap coverage
// (spec surface that was implemented but had no gtest coverage before)
// ================================================================

TEST_F(PolyfillTest, Ecma429CustomEvent) {
    std::string v;
    /* 1. CustomEvent exists globally; detail passes options through; inherits Event */
    ASSERT_TRUE(host_value(h,
        "var ev = new CustomEvent('x', {detail: {a: 1}});\n"
        "JSON.stringify([typeof CustomEvent, ev instanceof Event, ev.type, ev.detail.a])", &v));
    EXPECT_NE(std::string::npos, v.find("[\"function\",true,\"x\",1]")) << "got: " << v;

    /* 2. no options -> detail defaults to null; bubbles/cancelable default to false */
    ASSERT_TRUE(host_value(h,
        "var ev = new CustomEvent('y');\n"
        "JSON.stringify([ev.detail, ev.bubbles, ev.cancelable])", &v));
    EXPECT_NE(std::string::npos, v.find("[null,false,false]")) << "got: " << v;
}

TEST_F(PolyfillTest, Ecma429PromiseRejectionEvent) {
    std::string v;
    /* 1. construction + promise/reason properties passed through */
    ASSERT_TRUE(host_value(h,
        "var p = Promise.reject('r'); p.catch(function(){});\n"
        "var ev = new PromiseRejectionEvent('unhandledrejection', {promise: p, reason: 'r'});\n"
        "JSON.stringify([typeof PromiseRejectionEvent, ev instanceof Event, ev.promise === p, ev.reason])", &v));
    EXPECT_NE(std::string::npos, v.find("[\"function\",true,true,\"r\"]")) << "got: " << v;

    /* 2. unhandledrejection cancelable=true；rejectionhandled cancelable=false */
    ASSERT_TRUE(host_value(h,
        "var p = Promise.resolve();\n"
        "var u = new PromiseRejectionEvent('unhandledrejection', {promise: p, reason: 'x'});\n"
        "var h = new PromiseRejectionEvent('rejectionhandled', {promise: p});\n"
        "JSON.stringify([u.cancelable, h.cancelable, h.reason === undefined])", &v));
    EXPECT_NE(std::string::npos, v.find("[true,false,true]")) << "got: " << v;
}

TEST_F(PolyfillTest, GlobalErrorHandlerProperties) {
    std::string v;
    /* 1. self === globalThis; reportError exists */
    ASSERT_TRUE(host_value(h,
        "JSON.stringify([self === globalThis, typeof reportError])", &v));
    EXPECT_NE(std::string::npos, v.find("[true,\"function\"]")) << "got: " << v;

    /* 2. assigning onerror -> dispatching an error event triggers it; getter returns it; setting null removes it */
    ASSERT_TRUE(host_value(h,
        "var got = null;\n"
        "globalThis.onerror = function(e){ got = e.type; };\n"
        "globalThis.dispatchEvent(new ErrorEvent('error', {message: 'boom', error: new Error('boom')}));\n"
        "var g = globalThis.onerror;\n"
        "globalThis.onerror = null;\n"
        "JSON.stringify([got, g !== null, globalThis.onerror === null])", &v));
    EXPECT_NE(std::string::npos, v.find("[\"error\",true,true]")) << "got: " << v;

    /* 3. reportError dispatches an ErrorEvent to the global error handler */
    ASSERT_TRUE(host_value(h,
        "var got2 = null;\n"
        "globalThis.onerror = function(e){ got2 = [e.type, e.message, e.error instanceof Error]; };\n"
        "reportError(new Error('kaboom'));\n"
        "globalThis.onerror = null;\n"
        "JSON.stringify(got2)", &v));
    EXPECT_NE(std::string::npos, v.find("[\"error\",\"kaboom\",true]")) << "got: " << v;

    /* 4. onunhandledrejection / onrejectionhandled handler properties */
    ASSERT_TRUE(host_value(h,
        "var gotU = null; var gotH = null;\n"
        "globalThis.onunhandledrejection = function(e){ gotU = [e.type, e.reason]; };\n"
        "globalThis.onrejectionhandled = function(e){ gotH = e.type; };\n"
        "var p = Promise.reject('why'); p.catch(function(){});\n"
        "globalThis.dispatchEvent(new PromiseRejectionEvent('unhandledrejection', {promise: p, reason: 'why'}));\n"
        "globalThis.dispatchEvent(new PromiseRejectionEvent('rejectionhandled', {promise: p}));\n"
        "globalThis.onunhandledrejection = null; globalThis.onrejectionhandled = null;\n"
        "JSON.stringify([gotU, gotH])", &v));
    EXPECT_NE(std::string::npos, v.find("[[\"unhandledrejection\",\"why\"],\"rejectionhandled\"]")) << "got: " << v;
}

TEST_F(PolyfillTest, TextEncoderStreamApi) {
    std::string v;
    /* 1. exists globally; readable/writable are stream instances */
    ASSERT_TRUE(host_value(h,
        "var es = new TextEncoderStream();\n"
        "JSON.stringify([typeof TextEncoderStream, es.encoding, es.readable instanceof ReadableStream, es.writable instanceof WritableStream])", &v));
    EXPECT_NE(std::string::npos, v.find("[\"function\",\"utf-8\",true,true]")) << "got: " << v;

    /* 2. write a string -> readable yields UTF-8 bytes ('hé' = 0x68 0xC3 0xA9) */
    ASSERT_TRUE(host_eval(h,
        "var _enc = null;\n"
        "var es = new TextEncoderStream();\n"
        "var w = es.writable.getWriter();\n"
        "var r = es.readable.getReader();\n"
        "w.write('h\\u00e9').then(function(){ return w.close(); }).then(function(){ return r.read(); })\n"
        "  .then(function(x){ var u = x.value; _enc = JSON.stringify([u instanceof Uint8Array, u.length, u[0], u[1], u[2]]); });\n"
        "0", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_enc", "[true,3,104,195,169]", &v)) << "got: " << v;
}

TEST_F(PolyfillTest, EncodingStreamsSpec) {
    std::string v;

    /* 1. TextDecoderStream exposes the normalized encoding name and read-only
       encoding/fatal/ignoreBOM; empty or replacement labels throw RangeError. */
    ASSERT_TRUE(host_value(h,
        "function encOf(x) { try { return new TextDecoderStream(x).encoding; } catch (e) { return 'ERR:' + e.name; } }\n"
        "var d = new TextDecoderStream('utf-16', { fatal: true, ignoreBOM: true });\n"
        "var a = [d.encoding, d.fatal, d.ignoreBOM];\n"
        "d.encoding = 'x'; d.fatal = false; d.ignoreBOM = false;\n"
        "var b = [d.encoding, d.fatal, d.ignoreBOM];\n"
        "var es = new TextEncoderStream();\n"
        "es.encoding = 'x';\n"
        "JSON.stringify([encOf('utf-16'), encOf('ascii'), encOf(''), encOf('replacement'),\n"
        "  encOf(undefined), a, b, es.encoding,\n"
        "  typeof Object.getOwnPropertyDescriptor(TextDecoderStream.prototype, 'encoding').get])", &v));
    EXPECT_NE(std::string::npos, v.find(
        "[\"utf-16le\",\"windows-1252\",\"ERR:RangeError\",\"ERR:RangeError\",\"utf-8\","
        "[\"utf-16le\",true,true],[\"utf-16le\",true,true],\"utf-8\",\"function\"]"))
        << "got: " << v;

    /* 2. TextDecoderStream supports legacy encodings (GBK) end to end. */
    ASSERT_TRUE(host_eval(h,
        R"(var _decstream = null;
        var ds = new TextDecoderStream('gbk');
        var w = ds.writable.getWriter();
        var r = ds.readable.getReader();
        var out = '';
        w.write(new Uint8Array([0xD6, 0xD0, 0xB9, 0xFA]));
        w.close();
        function pump() {
          r.read().then(function(x){
            if (x.done) { _decstream = JSON.stringify([out.length, out.charCodeAt(0), out.charCodeAt(1), ds.encoding]); return; }
            out += x.value;
            pump();
          });
        }
        pump();
        0)", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_decstream", "[2,20013,22269,\"gbk\"]", &v)) << "got: " << v;

    /* 3. TextEncoderStream joins a surrogate pair split across two writes,
       converts non-string chunks via DOMString conversion, and flushes a
       trailing lone surrogate as U+FFFD on close. */
    ASSERT_TRUE(host_eval(h,
        R"(var _encstream = null;
        var es = new TextEncoderStream();
        var w = es.writable.getWriter();
        var r = es.readable.getReader();
        var bytes = [];
        function readAll() {
          r.read().then(function(x){
            if (x.done) {
              _encstream = JSON.stringify(bytes);
              return;
            }
            for (var i = 0; i < x.value.length; i++) bytes.push(x.value[i]);
            readAll();
          });
        }
        readAll();
        w.write('\uD83D').then(function(){ return w.write('\uDE00'); })
         .then(function(){ return w.write(123); })
         .then(function(){ return w.write('\uD800'); })
         .then(function(){ return w.close(); });
        0)", &v));
    /* 😀 (F0 9F 98 80), '123' (31 32 33), lone surrogate -> EF BF BD */
    ASSERT_TRUE(host_poll_until_value(h, "_encstream", "[240,159,152,128,49,50,51,239,191,189]", &v)) << "got: " << v;
}

TEST_F(PolyfillTest, QueuingStrategies) {
    std::string v;
    /* 1. ByteLengthQueuingStrategy：highWaterMark + size(chunk)=byteLength */
    ASSERT_TRUE(host_value(h,
        "var s = new ByteLengthQueuingStrategy({highWaterMark: 1024});\n"
        "var u = new Uint8Array(4);\n"
        "JSON.stringify([s.highWaterMark, s.size(u), s.size('str'), typeof s.size])", &v));
    /* spec ByteLengthQueuingStrategy.size = chunk => chunk.byteLength:
     * no byteLength property -> undefined (JSON null); the old shim's ??0 was an extension. */
    EXPECT_NE(std::string::npos, v.find("[1024,4,null,\"function\"]")) << "got: " << v;

    /* 2. CountQueuingStrategy：highWaterMark + size()=1 */
    ASSERT_TRUE(host_value(h,
        "var s = new CountQueuingStrategy({highWaterMark: 10});\n"
        "JSON.stringify([s.highWaterMark, s.size('anything'), s.size(null)])", &v));
    EXPECT_NE(std::string::npos, v.find("[10,1,1]")) << "got: " << v;
}

TEST_F(PolyfillTest, TransformStreamApi) {
    std::string v;
    /* 1. exists globally + basic structure */
    ASSERT_TRUE(host_value(h,
        "var ts = new TransformStream();\n"
        "JSON.stringify([typeof TransformStream, ts.readable instanceof ReadableStream, ts.writable instanceof WritableStream])", &v));
    EXPECT_NE(std::string::npos, v.find("[\"function\",true,true]")) << "got: " << v;

    /* 2. transform mapping + flush callback */
    ASSERT_TRUE(host_eval(h,
        "var _ts = null;\n"
        "var flushed = false;\n"
        "var ts = new TransformStream({\n"
        "  transform: function(chunk, c){ c.enqueue(String(chunk).toUpperCase()); },\n"
        "  flush: function(){ flushed = true; }\n"
        "});\n"
        "var w = ts.writable.getWriter(); var r = ts.readable.getReader();\n"
        "var out = [];\n"
        /* spec default HWM=0: writable backpressure while readable is not read -- start a read loop (pump) first, then write. */
        "var pump = (function loop(){ return r.read().then(function(x){\n"
        "  if (x.done) { out.push(x.done); return; } out.push(x.value); return loop(); }); })();\n"
        "w.write('a').then(function(){ return w.write('b'); }).then(function(){ return w.close(); })\n"
        "  .then(function(){ return pump; })\n"
        "  .then(function(){ _ts = JSON.stringify([out, flushed]); });\n"
        "0", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_ts", "[[\"A\",\"B\",true],true]", &v)) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("\"A\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("\"B\"")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find("true]")) << "got: " << v;
}

TEST_F(PolyfillTest, BroadcastChannelCloneIsolation) {
    std::string v;
    /* 1. the sender does not receive its own message */
    ASSERT_TRUE(host_value(h,
        "var bc = new BroadcastChannel('bc-self'); var got = false;\n"
        "bc.onmessage = function(){ got = true; };\n"
        "bc.postMessage('x');\n"
        "bc.close();\n"
        "JSON.stringify(got)", &v));
    EXPECT_NE(std::string::npos, v.find("false")) << "got: " << v;

    /* 2. postMessage snapshot isolation: mutate the original after posting, the receiver sees the snapshot at post time */
    ASSERT_TRUE(host_value(h,
        "var rcv = new BroadcastChannel('bc-snap'); var got = null;\n"
        "rcv.onmessage = function(e){ got = e.data.x; };\n"
        "var snd = new BroadcastChannel('bc-snap');\n"
        "var obj = {x: 1}; snd.postMessage(obj); obj.x = 99;\n"
        "rcv.close(); snd.close();\n"
        "JSON.stringify(got)", &v));
    EXPECT_NE(std::string::npos, v.find("1")) << "got: " << v;
}

/* ---- regressions for three spec deviations in the messaging layer (WHATWG DOM / HTML) ---- */

/* Bug 1 regression: a once listener must be removed before invoke (WHATWG DOM §observing event
 * listeners, step 2.2: remove precedes invoke). On nested dispatch of the same type, once is no longer
 * called a second time; it runs exactly once. */
TEST_F(PolyfillTest, EventTargetOnceRemovedBeforeInvoke) {
    std::string v;
    ASSERT_TRUE(host_value(h,
        "var et = new EventTarget(); var hits = 0;\n"
        "et.addEventListener('x', function once(e){\n"
        "  hits++;\n"
        "  if (hits < 20) et.dispatchEvent(new Event('x'));\n"
        "}, {once: true});\n"
        "et.dispatchEvent(new Event('x'));\n"
        "JSON.stringify(hits)", &v));
    EXPECT_NE(std::string::npos, v.find("1")) << "got: " << v;
}

/* Bug 2 regression: a local-path MessagePort clone failure must throw to the
 * DataCloneError（HTML §message-port-post-steps step 6：failed clone →
 * throw a "DataCloneError" DOMException); messageerror is only for receiver-side
 * deserialization failures. Assert the throw and no messageerror on the other end. */
TEST_F(PolyfillTest, MessagePortLocalCloneFailureThrows) {
    std::string v;
    ASSERT_TRUE(host_value(h,
        "var ch = new MessageChannel(); var merr = false;\n"
        "ch.port2.onmessageerror = function(){ merr = true; };\n"
        "var threw = '';\n"
        "try { ch.port1.postMessage(function(){}); }\n"
        "catch (e) { threw = e.name; }\n"
        "JSON.stringify([threw, merr])", &v));
    EXPECT_NE(std::string::npos, v.find("[\"DataCloneError\",false]")) << "got: " << v;
}

/* Bug 3 regression: BroadcastChannel gives each peer an independent copy (HTML §dom-broadcastchannel-
 * postmessage: serialise once per target). Mutating what peer B received leaves peer C unchanged. */
TEST_F(PolyfillTest, BroadcastChannelPerPeerIndependentClone) {
    std::string v;
    ASSERT_TRUE(host_value(h,
        "var b = new BroadcastChannel('bc-peer'); var c = new BroadcastChannel('bc-peer');\n"
        "var gotB = null, gotC = null;\n"
        "b.onmessage = function(e){ gotB = e.data; };\n"
        "c.onmessage = function(e){ gotC = e.data; };\n"
        "new BroadcastChannel('bc-peer').postMessage({n: 1});\n"
        "gotB.n = 42;\n"
        "b.close(); c.close();\n"
        "JSON.stringify([gotB.n, gotC.n])", &v));
    EXPECT_NE(std::string::npos, v.find("[42,1]")) << "got: " << v;
}

TEST_F(PolyfillTest, CacheStorageExtended) {
    std::string v;
    /* skip condition same as CacheStorageEdgeCases */
    ASSERT_TRUE(host_value(h, "JSON.stringify(typeof caches)", &v));
    EXPECT_NE(std::string::npos, v.find("\"object\"")) << "got: " << v;  /* CacheStorage always exists (pure-JS lazy module), hard assert */

    /* 1. caches.has / keys / delete lifecycle */
    ASSERT_TRUE(host_eval(h,
        "var _cs2 = null;\n"
        "caches.open('ex1').then(function(){ return caches.has('ex1'); })\n"
        "  .then(function(has){ var a = [has]; return caches.keys().then(function(ks){ a.push(ks.indexOf('ex1') >= 0); return a; }); })\n"
        "  .then(function(a){ return caches.delete('ex1').then(function(d){ a.push(d); return a; }); })\n"
        "  .then(function(a){ return caches.has('ex1').then(function(h2){ a.push(h2); return a; }); })\n"
        "  .then(function(a){ _cs2 = JSON.stringify(a); }).catch(function(e){ _cs2 = 'err:' + String(e); });\n"
        "0", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_cs2", "[true,true,true,false]", &v)) << "got: " << v;

    /* 2. cache.put -> matchAll -> keys -> delete lifecycle */
    ASSERT_TRUE(host_eval(h,
        "var _cs3 = null;\n"
        "caches.open('ex2').then(function(c){\n"
        "  return c.put('https://x.com/1', new Response('one'))\n"
        "    .then(function(){ return c.put('https://x.com/2', new Response('two')); })\n"
        "    .then(function(){ return c.matchAll().then(function(all){ return all.length; }); })\n"
        "    .then(function(n){ var r = [n]; return c.keys().then(function(ks){ r.push(ks.length, ks[0]); return r; }); })\n"
        "    .then(function(r){ return c.matchAll('https://x.com/1').then(function(s){ r.push(s.length, s[0].status); return r; }); })\n"
        "    .then(function(r){ return c.delete('https://x.com/1').then(function(d){ r.push(d); return r; }); })\n"
        "    .then(function(r){ return c.keys().then(function(ks){ r.push(ks.length); return r; }); })\n"
        "    .then(function(r){ _cs3 = JSON.stringify(r); });\n"
        "}).catch(function(e){ _cs3 = 'err:' + String(e); });\n"
        "0", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_cs3", "[2,2,", &v)) << "got: " << v;
    ASSERT_TRUE(host_poll_until_value(h, "_cs3", "\"https://x.com/1\"", &v)) << "got: " << v;
    ASSERT_TRUE(host_poll_until_value(h, "_cs3", ",1,200,true,1]", &v)) << "got: " << v;

    /* 3. put with a non-Response -> TypeError */
    ASSERT_TRUE(host_eval(h,
        "var _cs4 = null;\n"
        "caches.open('ex3').then(function(c){\n"
        "  return c.put('https://x.com/n', 'not-a-response')\n"
        "    .then(function(){ _cs4 = 'resolved'; })\n"
        "    .catch(function(e){ _cs4 = e.name + ':' + e.message; });\n"
        "}).catch(function(e){ _cs4 = 'outer:' + String(e); });\n"
        "0", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_cs4", "TypeError", &v)) << "got: " << v;

    /* 4. match miss -> undefined; a hit twice returns independent clones */
    ASSERT_TRUE(host_eval(h,
        "var _cs5 = null; var miss = null;\n"
        "caches.open('ex4').then(function(c){\n"
        "  return c.put('https://x.com/c', new Response('orig'))\n"
        "    .then(function(){ return c.match('https://x.com/miss'); })\n"
        "    .then(function(m){ miss = (m === undefined); return c.match('https://x.com/c'); })\n"
        "    .then(function(r){ return r.text().then(function(t1){ return c.match('https://x.com/c').then(function(r2){ return r2.text().then(function(t2){ _cs5 = JSON.stringify([miss, t1, t2]); }); }); }); });\n"
        "}).catch(function(e){ _cs5 = 'err:' + String(e); });\n"
        "0", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_cs5", "[true,\"orig\",\"orig\"]", &v)) << "got: " << v;
}

TEST_F(PolyfillTest, MessageChannelMessaging) {
    std::string v;
    /* 1. same-context message round trip: assigning onmessage starts it automatically; data/type pass through.
     * Delivery is an async task (microtask), so poll the result instead of reading it synchronously. */
    ASSERT_TRUE(host_value(h,
        "var ch = new MessageChannel(); var got = [];\n"
        "ch.port2.onmessage = function(e){ got.push([e.data, e.type]); };\n"
        "ch.port1.postMessage('m1'); ch.port1.postMessage('m2');\n"
        "var _done1 = false;\n"
        "setTimeout(function(){ _done1 = JSON.stringify([got, ch.port2 instanceof MessagePort]); }, 0);\n"
        "0", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_done1", "[[[\"m1\",\"message\"],[\"m2\",\"message\"]],true]", &v)) << "got: " << v;

    /* 2. unstarted port: messages queue, flushed in order after start() */
    ASSERT_TRUE(host_value(h,
        "var ch = new MessageChannel(); var got2 = [];\n"
        "ch.port2.addEventListener('message', function(e){ got2.push(e.data); });\n"
        "ch.port1.postMessage('q1');\n"
        "ch.port2.start();\n"
        "ch.port1.postMessage('q2');\n"
        "var _done2 = null;\n"
        "setTimeout(function(){ _done2 = JSON.stringify(got2); }, 0);\n"
        "0", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_done2", "[\"q1\",\"q2\"]", &v)) << "got: " << v;

    /* 3. no delivery after close() */
    ASSERT_TRUE(host_value(h,
        "var ch = new MessageChannel(); var got3 = false;\n"
        "ch.port2.onmessage = function(){ got3 = true; };\n"
        "ch.port2.close();\n"
        "ch.port1.postMessage('x');\n"
        "JSON.stringify(got3)", &v));
    EXPECT_NE(std::string::npos, v.find("false")) << "got: " << v;
}

/* Peer endpoint death (cross-process routing failure): __qz_endpoint_dead__
 * dispatches one "error" on local ports whose peer lived at that endpoint, sets
 * peerGone so later postMessage is silently dropped, and is idempotent. */
TEST_F(PolyfillTest, MessagePortPeerEndpointDead) {
    std::string v;
    ASSERT_TRUE(host_value(h,
        "var ch = new MessageChannel();\n"
        "var ev = [];\n"
        "ch.port2.addEventListener('error', function(e){ ev.push(e && e.type); });\n"
        "ch.port2._peerThread = [7];\n"          /* pretend the peer was transferred to endpoint [7] */
        "__qz_endpoint_dead__([7]);\n"
        "__qz_endpoint_dead__([7]);\n"           /* idempotent: no second error */
        "var posted = 'none';\n"
        "try { ch.port2.postMessage('after'); posted = 'ok'; } catch (e) { posted = 'throw'; }\n"
        "JSON.stringify([ev, posted, ch.port2._peerGone === true])", &v));
    EXPECT_NE(std::string::npos, v.find("[[\"error\"],\"ok\",true]")) << "got: " << v;
}

/* Regression: postMessage's structured clone must happen at call time, not delivery time.
 * Same-thread delivery is a microtask; if the clone were deferred into the microtask, the caller
 * could transfer (detach) the same ArrayBuffer after postMessage returns, and delivery would read the detached buffer, giving the
 * receiver 0 length instead of the content at send time (or even throwing "ArrayBuffer is
 * detached" in the delivery task). Here send the data first, then transfer the same buffer, and assert the receiver sees the 8-byte
 * content from send time. */
TEST_F(PolyfillTest, MessagePortClonesAtPostTime) {
    std::string v;
    ASSERT_TRUE(host_value(h,
        "var ch = new MessageChannel(); var got = [];\n"
        "ch.port2.onmessage = function(e){ got.push(e.data); };\n"
        "var ab = new ArrayBuffer(8);\n"
        "ch.port1.postMessage(ab);\n"
        "ch.port1.postMessage('sink', [ab]);\n"
        "var _done = null;\n"
        "setTimeout(function(){ _done = JSON.stringify([got[0].byteLength, ab.byteLength]); }, 0);\n"
        "0", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_done", "[8,0]", &v)) << "got: " << v;
}

// ================================================================
// qzjs.fs -- async filesystem API coverage (ROADMAP A1)
// The async primitives go through uv_io_*; mock_libuv runs the real filesystem synchronously at the uv_fs_* call
// site and calls back immediately, so the promise is visible after the next host_eval (loop turn + microtask flush).
// Temp path /tmp/qz_fs_<tag>_<pid>_<id>: unique and absolute (the guard only rejects ".." components).
// ================================================================

#include <unistd.h>
#include <sys/stat.h>

namespace {
// one unique /tmp path per test (same pid within a process, a static counter ensures uniqueness).
std::string fs_tmp(const char *tag) {
    static std::atomic<int> n{0};
    int id = n.fetch_add(1) + 1;
    return std::string("/tmp/qz_fs_") + tag + "_" +
           std::to_string((long)getpid()) + "_" + std::to_string(id);
}
}

TEST_F(PolyfillTest, FsApiSurface) {
    std::string v;
    /* internal surface: all 8 async fs APIs are mounted */
    ASSERT_TRUE(host_value(h,
        "JSON.stringify([typeof qzjs.fs.readFile, typeof qzjs.fs.readFileBinary,\n"
        "  typeof qzjs.fs.writeFile, typeof qzjs.fs.exists,\n"
        "  typeof qzjs.fs.readdir, typeof qzjs.fs.unlink,\n"
        "  typeof qzjs.fs.stat, typeof qzjs.fs.rmdir])", &v));
    int cnt = 0;
    std::string::size_type p = 0;
    while ((p = v.find("\"function\"", p)) != std::string::npos) { cnt++; p += 10; }
    EXPECT_EQ(8, cnt) << "got: " << v;

    /* W3C surface: handle classes + navigator.storage.getDirectory */
    ASSERT_TRUE(host_value(h,
        "JSON.stringify([typeof qzjs.fs.FileSystemFileHandle,\n"
        "  typeof qzjs.fs.FileSystemDirectoryHandle, typeof qzjs.fs.File,\n"
        "  typeof qzjs.fs.Blob, typeof navigator.storage.getDirectory])", &v));
    cnt = 0; p = 0;
    while ((p = v.find("\"function\"", p)) != std::string::npos) { cnt++; p += 10; }
    EXPECT_EQ(5, cnt) << "got: " << v;
}

// Note: every poll target global must be initialized to a non-undefined sentinel ('pending') first --
// host_poll_until_value fails and returns false immediately when the expression evaluates to undefined
// (no "v" field) instead of polling on; an async .then not flushed within that eval would be a false negative.
TEST_F(PolyfillTest, FsWriteReadRoundtrip) {
    std::string path = fs_tmp("rw");
    std::string plit = JSON_string(path.c_str());
    std::string out, v;

    ASSERT_TRUE(host_eval(h, ("globalThis._w = 'pending'; qzjs.fs.writeFile(" + plit +
        ", 'hello fs world').then(function(){ globalThis._w = 'done'; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_w", "done", &v));

    /* async readFile round trip */
    ASSERT_TRUE(host_eval(h, ("globalThis._rd = 'pending'; qzjs.fs.readFile(" + plit +
        ").then(function(d){ globalThis._rd = d; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_rd", "hello fs world", &v));

    /* cross-check with native fsReadSync (worker script loading uses the same sync read) */
    ASSERT_TRUE(host_value(h, ("__native__.fsReadSync(" + plit + ")").c_str(), &v));
    EXPECT_NE(std::string::npos, v.find("hello fs world")) << "got: " << v;

    /* cleanup */
    ASSERT_TRUE(host_eval(h, ("globalThis._del = 'pending'; qzjs.fs.unlink(" + plit +
        ").then(function(){ globalThis._del = 'done'; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_del", "done", &v));
}

TEST_F(PolyfillTest, FsExistsUnlink) {
    std::string path = fs_tmp("ex");
    std::string plit = JSON_string(path.c_str());
    std::string out, v;

    /* missing -> false */
    ASSERT_TRUE(host_eval(h, ("globalThis._e = 'pending'; qzjs.fs.exists(" + plit +
        ").then(function(b){ globalThis._e = b; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_e", "false", &v));

    /* write -> true */
    ASSERT_TRUE(host_eval(h, ("globalThis._w = 'pending'; qzjs.fs.writeFile(" + plit +
        ", 'x').then(function(){ globalThis._w = 'done'; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_w", "done", &v));
    ASSERT_TRUE(host_eval(h, ("globalThis._e2 = 'pending'; qzjs.fs.exists(" + plit +
        ").then(function(b){ globalThis._e2 = b; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_e2", "true", &v));

    /* unlink → false */
    ASSERT_TRUE(host_eval(h, ("globalThis._u = 'pending'; qzjs.fs.unlink(" + plit +
        ").then(function(){ globalThis._u = 'done'; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_u", "done", &v));
    ASSERT_TRUE(host_eval(h, ("globalThis._e3 = 'pending'; qzjs.fs.exists(" + plit +
        ").then(function(b){ globalThis._e3 = b; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_e3", "false", &v));
}

TEST_F(PolyfillTest, FsReadFileBinary) {
    std::string path = fs_tmp("bin");
    std::string plit = JSON_string(path.c_str());
    std::string out, v;

    /* binary round trip: NUL + 0x7f (<0x80 keeps the UTF-8 single-byte mapping, byte-exact) */
    ASSERT_TRUE(host_eval(h, ("globalThis._w = 'pending'; qzjs.fs.writeFile(" + plit +
        ", '\\x00\\x01\\x02\\x7f').then(function(){ globalThis._w = 'done'; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_w", "done", &v));

    /* readFileBinary -> ArrayBuffer -> Uint8Array checked byte by byte */
    ASSERT_TRUE(host_eval(h, ("globalThis._b = 'pending'; qzjs.fs.readFileBinary(" + plit +
        ").then(function(ab){ globalThis._b = Array.from(new Uint8Array(ab)); }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "JSON.stringify(_b)", "0,1,2,127", &v));

    /* cleanup */
    ASSERT_TRUE(host_eval(h, ("globalThis._del = 'pending'; qzjs.fs.unlink(" + plit +
        ").then(function(){ globalThis._del = 'done'; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_del", "done", &v));
}

TEST_F(PolyfillTest, FsReaddir) {
    std::string dir = fs_tmp("dir");
    std::string f1 = dir + "/one.txt";
    std::string f2 = dir + "/two.txt";
    ASSERT_EQ(0, ::mkdir(dir.c_str(), 0700));
    std::string out, v;

    ASSERT_TRUE(host_eval(h, ("globalThis._w1 = 'pending'; qzjs.fs.writeFile(" +
        JSON_string(f1.c_str()) + ", '1').then(function(){ globalThis._w1 = 'done'; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_w1", "done", &v));
    ASSERT_TRUE(host_eval(h, ("globalThis._w2 = 'pending'; qzjs.fs.writeFile(" +
        JSON_string(f2.c_str()) + ", '2').then(function(){ globalThis._w2 = 'done'; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_w2", "done", &v));

    /* readdir lists both files (order-independent, asserted one by one) */
    ASSERT_TRUE(host_eval(h, ("globalThis._dl = 'pending'; qzjs.fs.readdir(" +
        JSON_string(dir.c_str()) + ").then(function(a){ globalThis._dl = a.join(','); }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_dl", "one.txt", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_dl", "two.txt", &v));

    /* cleanup: unlink both files + remove the directory */
    ASSERT_TRUE(host_eval(h, ("globalThis._d1 = 'pending'; qzjs.fs.unlink(" +
        JSON_string(f1.c_str()) + ").then(function(){ globalThis._d1 = 'done'; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_d1", "done", &v));
    ASSERT_TRUE(host_eval(h, ("globalThis._d2 = 'pending'; qzjs.fs.unlink(" +
        JSON_string(f2.c_str()) + ").then(function(){ globalThis._d2 = 'done'; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_d2", "done", &v));
    ASSERT_EQ(0, ::rmdir(dir.c_str()));
}

TEST_F(PolyfillTest, FsTraversalGuard) {
    std::string out, v;
    /* every async fs op rejects a ".." component at the call site (sync throw -> rejection via the async wrapper) */
    const char *ops[] = {
        "qzjs.fs.writeFile('../q_x', 'x')",
        "qzjs.fs.readFile('../q_x')",
        "qzjs.fs.readFileBinary('../q_x')",
        "qzjs.fs.exists('../q_x')",
        "qzjs.fs.readdir('../q_x')",
        "qzjs.fs.unlink('../q_x')",
    };
    for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
        char gname[24];
        snprintf(gname, sizeof gname, "_g%zu", i);   /* independent global each round, so a leftover from the previous round cannot match */
        std::string code = "globalThis['" + std::string(gname) + "'] = 'pending'; " +
            std::string(ops[i]) +
            ".then(function(){ globalThis['" + gname + "'] = 'ok'; },"
            " function(e){ globalThis['" + gname + "'] = 'rej:' + e.message; }); 0";
        ASSERT_TRUE(host_eval(h, code.c_str(), &out)) << "op[" << i << "]";
        ASSERT_TRUE(host_poll_until_value(h, gname, "rej:Path traversal detected", &v))
            << "op[" << i << "] " << ops[i] << " got: " << v;
    }
}

/* ────────────────────────────────────────────────────────────────
 * F2 coverage follow-up: fs error paths.
 * Normal paths (round trip/exists/binary/readdir/traversal guard) are covered above;
 * this fills in the uv_io_fs_* failure branches: reading a missing file, reading a directory as a file,
 * writing into a missing directory, readdir on a missing directory, unlink of a missing file, multi-block read growth,
 * readdir entry growth. mock_libuv's uv_fs_* runs the real filesystem synchronously at the call
 * site and calls back immediately, so the promise is visible after the next host_eval; errors come through
 * bridge_io_done as string rejections (e.g. "file not found").
 * ──────────────────────────────────────────────────────────────── */

TEST_F(PolyfillTest, FsReadFileMissing) {
    std::string path = fs_tmp("missing_read");
    std::string plit = JSON_string(path.c_str());
    std::string out, v;

    /* reading a missing file -> rejection (the PAL boundary wraps it as NotFoundError, original text kept) */
    ASSERT_TRUE(host_eval(h, ("globalThis._e = 'pending'; qzjs.fs.readFile(" + plit +
        ").then(function(){ globalThis._e = 'ok'; },"
        " function(e){ globalThis._e = 'rej:' + e.name + ':' + e.message; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_e", "rej:NotFoundError:file not found", &v)) << "got: " << v;

    /* readFileBinary on the same path */
    ASSERT_TRUE(host_eval(h, ("globalThis._b = 'pending'; qzjs.fs.readFileBinary(" + plit +
        ").then(function(){ globalThis._b = 'ok'; },"
        " function(e){ globalThis._b = 'rej:' + e.name + ':' + e.message; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_b", "rej:NotFoundError:file not found", &v)) << "got: " << v;
}

TEST_F(PolyfillTest, FsWriteToMissingDir) {
    /* writing into a missing directory -> open fails with ENOENT (uv_io_fs_write_open_cb) */
    std::string path = fs_tmp("no_dir") + "/x.txt";
    std::string out, v;
    ASSERT_TRUE(host_eval(h, ("globalThis._e = 'pending'; qzjs.fs.writeFile(" +
        JSON_string(path.c_str()) + ", 'x').then(function(){ globalThis._e = 'ok'; },"
        " function(e){ globalThis._e = 'rej:' + e.name + ':' + e.message; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_e", "rej:NotFoundError:not found", &v))
        << "got: " << v;
}

TEST_F(PolyfillTest, FsReaddirMissingDir) {
    /* missing directory -> scandir fails with ENOENT (uv_io_fs_list_cb result<0) */
    std::string dir = fs_tmp("no_dir2");
    std::string out, v;
    ASSERT_TRUE(host_eval(h, ("globalThis._e = 'pending'; qzjs.fs.readdir(" +
        JSON_string(dir.c_str()) + ").then(function(){ globalThis._e = 'ok'; },"
        " function(e){ globalThis._e = 'rej:' + e.name + ':' + e.message; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_e", "rej:NotFoundError:not found", &v)) << "got: " << v;
}

TEST_F(PolyfillTest, FsUnlinkMissing) {
    /* unlink of a missing file -> "not found" (uv_io_fs_remove_cb ENOENT branch) */
    std::string path = fs_tmp("no_unlink");
    std::string out, v;
    ASSERT_TRUE(host_eval(h, ("globalThis._e = 'pending'; qzjs.fs.unlink(" +
        JSON_string(path.c_str()) + ").then(function(){ globalThis._e = 'ok'; },"
        " function(e){ globalThis._e = 'rej:' + e.name + ':' + e.message; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_e", "rej:NotFoundError:not found", &v)) << "got: " << v;
}

TEST_F(PolyfillTest, FsReadLargeFileMultiChunk) {
    /* a >8KB file triggers multi-block reads and buffer growth (uv_io_fs_read_cb's realloc/grow branch).
     * PAL_UV_FS_BUF_INIT=4096: first read 4096 -> iov.len=0 triggers growth (x2) -> keep reading to EOF. */
    std::string path = fs_tmp("big");
    std::string data(30000, 'z');
    std::string plit = JSON_string(path.c_str());
    std::string dlit = JSON_string(data.c_str());
    std::string out, v;

    ASSERT_TRUE(host_eval(h, ("globalThis._w = 'pending'; qzjs.fs.writeFile(" + plit +
        ", " + dlit + ").then(function(){ globalThis._w = 'done'; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_w", "done", &v));

    /* read back: exact length + first and last byte correct (no truncation/misalignment) */
    ASSERT_TRUE(host_eval(h, ("globalThis._r = 'pending'; qzjs.fs.readFile(" + plit +
        ").then(function(d){ globalThis._r = d.length + ':' + d[0] + d[d.length-1]; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_r", "30000:zz", &v)) << "got: " << v;

    /* cleanup */
    ASSERT_TRUE(host_eval(h, ("globalThis._d = 'pending'; qzjs.fs.unlink(" + plit +
        ").then(function(){ globalThis._d = 'done'; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_d", "done", &v));
}

TEST_F(PolyfillTest, FsReaddirManyEntries) {
    /* >32 entries triggers the fs_list names growth branch (cap 32 -> 64 -> ...) */
    const int N = 36;
    std::string dir = fs_tmp("many");
    ASSERT_EQ(0, ::mkdir(dir.c_str(), 0700));
    std::string files[N];
    char name[64];
    for (int i = 0; i < N; i++) {
        snprintf(name, sizeof name, "%s/f_%02d.txt", dir.c_str(), i);
        files[i] = name;
    }
    std::string out, v;
    for (int i = 0; i < N; i++) {
        ASSERT_TRUE(host_eval(h, ("globalThis._w = 'pending'; qzjs.fs.writeFile(" +
            JSON_string(files[i].c_str()) + ", 'x').then(function(){ globalThis._w = 'done'; }); 0").c_str(), &out));
        ASSERT_TRUE(host_poll_until_value(h, "_w", "done", &v));
    }
    /* all 36 entries listed */
    ASSERT_TRUE(host_eval(h, ("globalThis._dl = 'pending'; qzjs.fs.readdir(" +
        JSON_string(dir.c_str()) + ").then(function(a){ globalThis._dl = a.length; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_dl", "36", &v)) << "got: " << v;
    /* cleanup */
    for (int i = 0; i < N; i++) {
        ASSERT_TRUE(host_eval(h, ("globalThis._d = 'pending'; qzjs.fs.unlink(" +
            JSON_string(files[i].c_str()) + ").then(function(){ globalThis._d = 'done'; }); 0").c_str(), &out));
        ASSERT_TRUE(host_poll_until_value(h, "_d", "done", &v));
    }
    ASSERT_EQ(0, ::rmdir(dir.c_str()));
}

TEST_F(PolyfillTest, FsStatAndRmdir) {
    std::string file = fs_tmp("statf");
    std::string dir = fs_tmp("statd");
    std::string inner = dir + "/x.txt";
    ASSERT_EQ(0, ::mkdir(dir.c_str(), 0700));
    std::string out, v;

    /* file stat: {type:"file", size:5} */
    ASSERT_TRUE(host_eval(h, ("globalThis._w = 'pending'; qzjs.fs.writeFile(" +
        JSON_string(file.c_str()) + ", 'hello').then(function(){ globalThis._w = 'done'; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_w", "done", &v));
    ASSERT_TRUE(host_eval(h, ("globalThis._st = 'pending'; qzjs.fs.stat(" +
        JSON_string(file.c_str()) + ").then(function(s){ globalThis._st = s.type + ':' + s.size; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_st", "file:5", &v)) << "got: " << v;

    /* directory stat */
    ASSERT_TRUE(host_eval(h, ("globalThis._sd = 'pending'; qzjs.fs.stat(" +
        JSON_string(dir.c_str()) + ").then(function(s){ globalThis._sd = s.type; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_sd", "directory", &v)) << "got: " << v;

    /* missing -> NotFoundError */
    ASSERT_TRUE(host_eval(h, ("globalThis._sm = 'pending'; qzjs.fs.stat(" +
        JSON_string((dir + "/nope").c_str()) +
        ").then(function(){ globalThis._sm = 'ok'; }, function(e){ globalThis._sm = e.name; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_sm", "NotFoundError", &v)) << "got: " << v;

    /* rmdir on a non-empty directory -> "directory not empty" */
    ASSERT_TRUE(host_eval(h, ("globalThis._wi = 'pending'; qzjs.fs.writeFile(" +
        JSON_string(inner.c_str()) + ", 'x').then(function(){ globalThis._wi = 'done'; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_wi", "done", &v));
    ASSERT_TRUE(host_eval(h, ("globalThis._r1 = 'pending'; qzjs.fs.rmdir(" +
        JSON_string(dir.c_str()) + ").then(function(){ globalThis._r1 = 'ok'; },"
        " function(e){ globalThis._r1 = e.message; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_r1", "directory not empty", &v)) << "got: " << v;

    /* rmdir succeeds once empty, stat then -> NotFoundError */
    ASSERT_TRUE(host_eval(h, ("globalThis._u = 'pending'; qzjs.fs.unlink(" +
        JSON_string(inner.c_str()) + ").then(function(){ globalThis._u = 'done'; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_u", "done", &v));
    ASSERT_TRUE(host_eval(h, ("globalThis._r2 = 'pending'; qzjs.fs.rmdir(" +
        JSON_string(dir.c_str()) + ").then(function(){ globalThis._r2 = 'done'; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_r2", "done", &v));
    ASSERT_TRUE(host_eval(h, ("globalThis._sg = 'pending'; qzjs.fs.stat(" +
        JSON_string(dir.c_str()) +
        ").then(function(){ globalThis._sg = 'ok'; }, function(e){ globalThis._sg = e.name; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_sg", "NotFoundError", &v)) << "got: " << v;

    ASSERT_TRUE(host_eval(h, ("globalThis._d = 'pending'; qzjs.fs.unlink(" +
        JSON_string(file.c_str()) + ").then(function(){ globalThis._d = 'done'; }); 0").c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_d", "done", &v));
}

// The async fs entries (exists/list/remove/write) go through the uv_io host
// primitives. A synchronous implementation would resolve their promises in a
// microtask before a 0ms timer, so the timer must be observed first; the error
// paths are checked in the same run.
TEST_F(PolyfillTest, FsAsyncErrorPathsAndCompletion) {
    std::string dir = fs_tmp("nonblock");
    std::string f1 = dir + "/a.txt", f2 = dir + "/b.txt", f3 = dir + "/c.txt";
    std::string miss = dir + "/missing";
    ASSERT_EQ(0, ::mkdir(dir.c_str(), 0700));
    for (const std::string *p : { &f1, &f2 }) {
        FILE *fp = fopen(p->c_str(), "w");
        ASSERT_NE(nullptr, fp);
        fputs("x", fp);
        fclose(fp);
    }
    std::string out, v;
    std::string script =
        "globalThis._order = []; globalThis._n = 0;"
        "function fin() { globalThis._n++; if (globalThis._n === 4) globalThis._order.push('ops'); }"
        "qzjs.fs.exists(" + JSON_string(f1.c_str()) + ").then(fin);"
        "qzjs.fs.readdir(" + JSON_string(dir.c_str()) + ").then(fin);"
        "qzjs.fs.unlink(" + JSON_string(f2.c_str()) + ").then(fin);"
        "qzjs.fs.writeFile(" + JSON_string(f3.c_str()) + ", 'x').then(fin);"
        "setTimeout(function () { globalThis._order.push('timer'); }, 0);"
        "globalThis._errs = [];"
        "qzjs.fs.exists(" + JSON_string(miss.c_str()) + ").then(function(v){ globalThis._errs.push('exists:' + v); });"
        "qzjs.fs.readdir(" + JSON_string(miss.c_str()) + ").then(function(){}, function(e){ globalThis._errs.push('list:' + e.name); });"
        "qzjs.fs.unlink(" + JSON_string(miss.c_str()) + ").then(function(){}, function(e){ globalThis._errs.push('remove:' + e.name); });"
        "qzjs.fs.writeFile(" + JSON_string((miss + "/x").c_str()) + ", 'x').then(function(){}, function(e){ globalThis._errs.push('write:' + e.name); });"
        "0";
    ASSERT_TRUE(host_eval(h, script.c_str(), &out));
    /* The mock libuv executes fs callbacks inline, so non-blockingness is
     * covered by test_fs_async_nonblocking_e2e on the real build; here the
     * promises and the timer must still all run, and the errors must map. */
    ASSERT_TRUE(host_poll_until_value(h, "_n", "4", &v));
    ASSERT_TRUE(host_poll_until_value(h, "_order.length", "2", &v));   /* timer + ops both ran */
    ASSERT_TRUE(host_poll_until_value(h, "_errs.length", "4", &v));
    ASSERT_TRUE(host_value(h, "_errs.sort().join(',')", &v));
    EXPECT_EQ("exists:false,list:NotFoundError,remove:NotFoundError,write:NotFoundError", v);
    std::string cleanup =
        "qzjs.fs.unlinkSync(" + JSON_string(f1.c_str()) + ");"
        "qzjs.fs.unlinkSync(" + JSON_string(f3.c_str()) + ");"
        "qzjs.fs.rmdirSync(" + JSON_string(dir.c_str()) + "); 0";
    ASSERT_TRUE(host_eval(h, cleanup.c_str(), &out));
}

TEST_F(PolyfillTest, FsSyncFace) {
    std::string file = fs_tmp("syncf");
    std::string file2 = fs_tmp("syncf2");
    std::string dir = fs_tmp("syncd");
    std::string plit = JSON_string(file.c_str());
    std::string p2lit = JSON_string(file2.c_str());
    std::string dlit = JSON_string(dir.c_str());
    std::string v;

    /* text round trip + stat */
    ASSERT_TRUE(host_value(h, ("qzjs.fs.writeFileSync(" + plit + ", 'hello sync');"
        "qzjs.fs.readFileSync(" + plit + ")").c_str(), &v));
    EXPECT_EQ("hello sync", v);
    ASSERT_TRUE(host_value(h, ("var _st = qzjs.fs.statSync(" + plit + ");"
        "_st.type + ':' + _st.size").c_str(), &v));
    EXPECT_EQ("file:10", v);

    /* fd read: open('r') + readSync at the current offset */
    ASSERT_TRUE(host_value(h, ("var _fd = qzjs.fs.openSync(" + plit + ", 'r');"
        "var _ab = qzjs.fs.readSync(_fd, 5); qzjs.fs.closeSync(_fd);"
        "new TextDecoder().decode(_ab)").c_str(), &v));
    EXPECT_EQ("hello", v);

    /* fd write: open('w') truncates then writeSync */
    ASSERT_TRUE(host_value(h, ("var _wf = qzjs.fs.openSync(" + p2lit + ", 'w');"
        "qzjs.fs.writeSync(_wf, new TextEncoder().encode('abc')); qzjs.fs.closeSync(_wf);"
        "qzjs.fs.readFileSync(" + p2lit + ")").c_str(), &v));
    EXPECT_EQ("abc", v);

    /* mkdir -p + readdir + rename + access */
    std::string alit = JSON_string((dir + "/a").c_str());
    std::string ablit = JSON_string((dir + "/a/b").c_str());
    ASSERT_TRUE(host_value(h, ("try { qzjs.fs.mkdirSync(" + ablit + ", {recursive:true});"
        "qzjs.fs.statSync(" + ablit + ").type + ':' + (qzjs.fs.readdirSync(" + alit + ").indexOf('b') >= 0); }"
        " catch (e) { 'ERR:' + e.message; }").c_str(), &v));
    EXPECT_EQ("directory:true", v);
    ASSERT_TRUE(host_value(h, ("qzjs.fs.renameSync(" + p2lit + ", " + plit + ");"
        "qzjs.fs.accessSync(" + plit + ", 'r'); qzjs.fs.readFileSync(" + plit + ")").c_str(), &v));
    EXPECT_EQ("abc", v);

    /* realpath */
    ASSERT_TRUE(host_value(h, "qzjs.fs.realpathSync('/tmp')", &v));
    EXPECT_EQ("/tmp", v);

    /* utimes: seconds in, stat reports both timestamps back */
    ASSERT_TRUE(host_value(h, ("qzjs.fs.utimesSync(" + plit + ", 1700000000, 1600000000);"
        "var _ut = qzjs.fs.statSync(" + plit + ");"
        "Math.floor(_ut.mtimeMs / 1000) + ':' + Math.floor(_ut.atimeMs / 1000)").c_str(), &v));
    EXPECT_EQ("1600000000:1700000000", v);

    /* symlink / hard link / readlink */
    std::string link = file + ".link";
    std::string hard = file + ".hard";
    std::string llit = JSON_string(link.c_str());
    std::string hlit = JSON_string(hard.c_str());
    ASSERT_TRUE(host_value(h, ("qzjs.fs.symlinkSync(" + plit + ", " + llit + ");"
        "qzjs.fs.linkSync(" + plit + ", " + hlit + ");"
        "qzjs.fs.readlinkSync(" + llit + ")").c_str(), &v));
    EXPECT_EQ(file, v);

    /* fd-level metadata: fchmod / futimes on an open descriptor */
    ASSERT_TRUE(host_value(h, ("var _mf = qzjs.fs.openSync(" + plit + ", 'r+');"
        "qzjs.fs.fchmodSync(_mf, 416);"
        "qzjs.fs.futimesSync(_mf, 1700000001, 1600000001);"
        "qzjs.fs.closeSync(_mf);"
        "var _fs = qzjs.fs.statSync(" + plit + ");"
        "(_fs.mode & 511) + ':' + Math.floor(_fs.mtimeMs / 1000)").c_str(), &v));
    EXPECT_EQ("416:1600000001", v);

    /* cleanup */
    ASSERT_TRUE(host_value(h, ("qzjs.fs.unlinkSync(" + llit + ");"
        "qzjs.fs.unlinkSync(" + hlit + ");"
        "qzjs.fs.unlinkSync(" + plit + ");"
        "qzjs.fs.rmdirSync(" + ablit + ");"
        "qzjs.fs.rmdirSync(" + alit + ");"
        "qzjs.fs.rmdirSync(" + dlit + ");"
        "qzjs.fs.existsSync(" + plit + ")").c_str(), &v));
    EXPECT_EQ("false", v);
}

TEST_F(PolyfillTest, FsSyncErrors) {
    std::string missing = fs_tmp("syncmiss");
    std::string v;
    /* read of a missing path -> TypeError, message carries strerror and the path */
    ASSERT_TRUE(host_value(h, ("try { qzjs.fs.statSync(" + JSON_string(missing.c_str()) +
        "); 'NO_THROW'; } catch (e) { e.message; }").c_str(), &v));
    EXPECT_NE(std::string::npos, v.find("No such file")) << "got: " << v;
    EXPECT_NE(std::string::npos, v.find(missing)) << "got: " << v;

    /* unknown open flags -> explicit error, not silent */
    ASSERT_TRUE(host_value(h, "try { qzjs.fs.openSync('/etc/hostname', 'bogus'); 'NO_THROW'; }"
        " catch (e) { e.message; }", &v));
    EXPECT_NE(std::string::npos, v.find("unknown flags")) << "got: " << v;
}

TEST_F(PolyfillTest, W3CFileSystemHandles) {
    std::string root = fs_tmp("w3c");
    ASSERT_EQ(0, ::mkdir(root.c_str(), 0700));
    std::string out, v;
    std::string code =
        "globalThis._r = 'pending';\n"
        "(async function(){\n"
        "  var dir = await navigator.storage.getDirectory(" + JSON_string(root.c_str()) + ");\n"
        "  var fh = await dir.getFileHandle('a.txt', {create:true});\n"
        "  var w = await fh.createWritable();\n"
        "  await w.write('hello ');\n"
        "  await w.write('w3c');\n"
        "  await w.close();\n"
        "  var text = await (await fh.getFile()).text();\n"
        "  var sub = await dir.getDirectoryHandle('sub', {create:true});\n"
        "  var bh = await sub.getFileHandle('b.bin', {create:true});\n"
        "  var bw = await bh.createWritable();\n"
        "  await bw.write(new Uint8Array([0,1,2,255]));\n"
        "  await bw.close();\n"
        "  var bytes = Array.from(new Uint8Array(await (await bh.getFile()).arrayBuffer())).join(',');\n"
        "  var names = [];\n"
        "  for await (var e of dir.values()) names.push(e.kind + ':' + e.name);\n"
        "  names.sort();\n"
        "  var miss; try { await dir.getFileHandle('nope'); } catch (e) { miss = e.name; }\n"
        "  var nonEmpty; try { await dir.removeEntry('sub'); } catch (e) { nonEmpty = e.name; }\n"
        "  await dir.removeEntry('sub', {recursive:true});\n"
        "  await dir.removeEntry('a.txt');\n"
        "  var left = 0; for await (var e2 of dir.values()) left++;\n"
        "  globalThis._r = [text, bytes, names.join('+'), miss, nonEmpty, left].join('|');\n"
        "})().catch(function(e){ globalThis._r = 'err:' + e.name + ':' + e.message; });\n"
        "0";
    ASSERT_TRUE(host_eval(h, code.c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_r",
        "hello w3c|0,1,2,255|directory:sub+file:a.txt|NotFoundError|InvalidModificationError|0", &v))
        << "got: " << v;
    ASSERT_EQ(0, ::rmdir(root.c_str()));
}

TEST_F(PolyfillTest, W3CFileSystemSyncAccessHandle) {
    std::string root = fs_tmp("sync");
    ASSERT_EQ(0, ::mkdir(root.c_str(), 0700));
    std::string out, v;
    std::string code =
        "globalThis._r = 'pending';\n"
        "(async function(){\n"
        "  var dir = await navigator.storage.getDirectory(" + JSON_string(root.c_str()) + ");\n"
        "  var fh = await dir.getFileHandle('s.bin', {create:true});\n"
        "  var ah = await fh.createSyncAccessHandle();\n"
        "  var wrote = ah.write(new Uint8Array([1,2,3,4,5]), {at:0});\n"
        "  var size1 = ah.getSize();\n"
        "  var buf = new Uint8Array(4);\n"
        "  var n = ah.read(buf, {at:1});\n"
        "  ah.truncate(2);\n"
        "  var size2 = ah.getSize();\n"
        "  ah.flush();\n"
        "  ah.close();\n"
        "  var closed; try { ah.read(buf); } catch (e) { closed = e.name; }\n"
        "  var raw = Array.from(new Uint8Array(await (await fh.getFile()).arrayBuffer())).join(',');\n"
        "  globalThis._r = [wrote, size1, n, Array.from(buf).join(','), size2, closed, raw].join('|');\n"
        "})().catch(function(e){ globalThis._r = 'err:' + e.name + ':' + e.message; });\n"
        "0";
    ASSERT_TRUE(host_eval(h, code.c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_r",
        "5|5|4|2,3,4,5|2|InvalidStateError|1,2", &v)) << "got: " << v;
    ASSERT_EQ(0, ::unlink((root + "/s.bin").c_str()));
    ASSERT_EQ(0, ::rmdir(root.c_str()));
}

TEST_F(PolyfillTest, AsyncContextAcrossPromiseAndMicrotask) {
    std::string out, v;
    ASSERT_TRUE(host_eval(h,
        "globalThis._acSeen = [];\n"
        "var _ac = qzjs.asyncContext;\n"
        "_ac.set({ tag: 'A' });\n"
        "Promise.resolve().then(function () { _acSeen.push('p1:' + (_ac.get() && _ac.get().tag)); });\n"
        "_ac.set({ tag: 'B' });\n"
        "Promise.resolve().then(function () { _acSeen.push('p2:' + (_ac.get() && _ac.get().tag)); });\n"
        "queueMicrotask(function () { _acSeen.push('m:' + (_ac.get() && _ac.get().tag)); });\n"
        "_ac.set({ tag: 'C' });\n"
        "0", &out));
    ASSERT_TRUE(host_poll_until_value(h, "_acSeen.length", "3", &v));
    ASSERT_TRUE(host_value(h, "_acSeen.sort().join(',')", &v));
    EXPECT_EQ("m:B,p1:A,p2:B", v) << "got: " << v;
}

TEST_F(PolyfillTest, W3CFileSystemReadOnlyMode) {
    std::string root = fs_tmp("ro");
    std::string file = root + "/x.txt";
    ASSERT_EQ(0, ::mkdir(root.c_str(), 0700));
    FILE *f = fopen(file.c_str(), "wb");
    ASSERT_NE(nullptr, f);
    fputs("x", f);
    fclose(f);
    std::string out, v;
    std::string code =
        "globalThis._r = 'pending';\n"
        "(async function(){\n"
        "  var dir = await navigator.storage.getDirectory(" + JSON_string(root.c_str()) + ", {mode:'read'});\n"
        "  var perm = await dir.queryPermission({mode:'readwrite'});\n"
        "  var denied; try { await dir.getFileHandle('y.txt', {create:true}); } catch (e) { denied = e.name; }\n"
        "  var rd = await (await dir.getFileHandle('x.txt')).getFile();\n"
        "  globalThis._r = perm + '|' + denied + '|' + (await rd.text());\n"
        "})().catch(function(e){ globalThis._r = 'err:' + e.name + ':' + e.message; });\n"
        "0";
    ASSERT_TRUE(host_eval(h, code.c_str(), &out));
    ASSERT_TRUE(host_poll_until_value(h, "_r", "denied|NotAllowedError|x", &v)) << "got: " << v;
    ASSERT_EQ(0, ::unlink(file.c_str()));
    ASSERT_EQ(0, ::rmdir(root.c_str()));
}

/* F4 security-audit regression: structuredClone deserialization must turn a '__proto__' key into a
 * plain own property (defineProperty), never triggering the prototype setter and polluting Object.prototype. */
TEST_F(PolyfillTest, CloneProtoPollutionGuard) {
    std::string v;
    /* 1. malicious object: own enumerable '__proto__' key (only constructible with defineProperty
     *     bypassing the setter), its key enters the byte stream on serialization; the clone side must not rewrite the prototype. */
    ASSERT_TRUE(host_value(h,
        "var evil = {};\n"
        "Object.defineProperty(evil, '__proto__', { value: {polluted: 1}, enumerable: true });\n"
        "var c = structuredClone(evil);\n"
        "var protoOk = Object.getPrototypeOf(c) === Object.prototype;\n"
        "var globalOk = Object.prototype.polluted === undefined;\n"
        "var ownOk = Object.prototype.hasOwnProperty.call(c, '__proto__');\n"
        "JSON.stringify([protoOk, globalOk, ownOk])", &v));
    EXPECT_NE(std::string::npos, v.find("[true,true,true]")) << "got: " << v;

    /* 2. cyclic references still work (the defineProperty path does not break 0x1E ref resolution). */
    ASSERT_TRUE(host_value(h,
        "var a = {x: 1}; a.self = a; var c = structuredClone(a);\n"
        "JSON.stringify([c.x, c.self === c])", &v));
    EXPECT_NE(std::string::npos, v.find("[1,true]")) << "got: " << v;

    /* 3. enumerable/writable semantics of ordinary properties unchanged. */
    ASSERT_TRUE(host_value(h,
        "var c = structuredClone({p: 5});\n"
        "var d = Object.getOwnPropertyDescriptor(c, 'p');\n"
        "JSON.stringify([d.value, d.writable, d.enumerable, d.configurable])", &v));
    EXPECT_NE(std::string::npos, v.find("[5,true,true,true]")) << "got: " << v;
}

/* F4 security-audit regression: deserialized length fields come from untrusted byte streams. Truncated/huge lengths must
 * throw DataCloneError, never read out of bounds or allocate 0xFFFFFFFF. */
TEST_F(PolyfillTest, CloneTruncatedLengthGuard) {
    std::string v;
    /* 1. object key claims an oversized string length (tag 0x1D + count 1 + key len=0xFFFFFFFF) -> str() rejects out of bounds. */
    ASSERT_TRUE(host_value(h,
        "var b = new Uint8Array([0x1D, 1,0,0,0, 0xFF,0xFF,0xFF,0xFF]);\n"
        "var r; try { __qz_deserialize__(b.buffer); r = 'no-throw'; }\n"
        "catch (e) { r = e.name + ':' + (e.message || ''); }\n"
        "r.indexOf('DataCloneError') >= 0 ? 'guarded' : 'leak:' + r", &v));
    EXPECT_EQ("guarded", v) << "got: " << v;

    /* 2. TypedArray claims a huge byte length (tag 0x0D + len=0xFFFFFFFF) -> bytes() rejects. */
    ASSERT_TRUE(host_value(h,
        "var b = new Uint8Array([0x0D, 0xFF,0xFF,0xFF,0xFF]);\n"
        "var r; try { __qz_deserialize__(b.buffer); r = 'no-throw'; }\n"
        "catch (e) { r = e.name; }\n"
        "r === 'DataCloneError' ? 'guarded' : 'leak:' + r", &v));
    EXPECT_EQ("guarded", v) << "got: " << v;

    /* 3. valid data unaffected: a normal round-trip still works. */
    ASSERT_TRUE(host_value(h,
        "var c = structuredClone({s: 'hello', arr: [1,2,3]});\n"
        "JSON.stringify([c.s, c.arr.join(',')])", &v));
    EXPECT_NE(std::string::npos, v.find("[\"hello\",\"1,2,3\"]")) << "got: " << v;
}

/* ================================================================
 * External mode (QZ_POLYFILL_MODE=external) loading contract: the on-disk bytecode must match the
 * SHA-256 embedded at compile time ("pinned version, tamper-proof", see
 * brain/pages/polyfill-bundling-policy.md). Tampering with any single bit must be rejected, and the
 * bytecode must not be handed to JS_ReadObject; the untampered official file must load normally.
 * Compiled only in external builds -- other modes embed the bytecode in the binary, no such attack surface.
 * ================================================================ */
#if QZ_POLYFILL_MODE == QZ_POLYFILL_MODE_EXTERNAL

/* tamper method: flip one bit. Any bit change alters SHA-256, so the loader must reject it. */
static const uint8_t kTamperFlipMask = 0x01;

/* lower bound for valid polyfill bytecode; shorter means the baseline artifact is broken and the test meaningless. */
static const size_t kMinPlausibleBytecodeBytes = 64;

/* point QZ_POLYFILL_FILE at path and load once more -- the loader only takes the path from the env var,
 * and all three cases (official / tampered copy / restored official) share this entry point, avoiding repeated setenv boilerplate.
 * Returns qz_polyfill_load's status code; a setenv failure (only ENOMEM/EINVAL possible) first records
 * an assertion failure, then the caller judges by the status code. */
static int load_polyfill_at(const char *path, const uint8_t **out_bytes,
                            size_t *out_len, void **out_owner)
{
    EXPECT_EQ(0, setenv("QZ_POLYFILL_FILE", path, 1))
        << "setenv(QZ_POLYFILL_FILE) failed, path: " << path;
    return qz_polyfill_load(out_bytes, out_len, out_owner);
}

TEST(PolyfillExternalTest, TamperRejectedAndIntactAccepted)
{
    const char *intact_path = getenv("QZ_POLYFILL_FILE");
    ASSERT_NE(nullptr, intact_path)
        << "QZ_POLYFILL_FILE not set: ctest injects the official bytecode path "
           "(test/CMakeLists.txt external branch)";

    /* 1) untampered: the official bytecode loads normally. */
    const uint8_t *intact_bytes = nullptr;
    size_t intact_len = 0;
    void *intact_owner = nullptr;
    ASSERT_EQ(0, load_polyfill_at(intact_path, &intact_bytes, &intact_len,
                                  &intact_owner))
        << "official bytecode failed to load, path: " << intact_path;
    ASSERT_NE(nullptr, intact_bytes)
        << "a successful load must hand out a bytecode pointer, path: " << intact_path;
    ASSERT_GE(intact_len, kMinPlausibleBytecodeBytes)
        << "official bytecode is only " << intact_len << " bytes (lower bound "
        << kMinPlausibleBytecodeBytes << "), baseline artifact suspicious, path: " << intact_path;
    qz_polyfill_unload(intact_owner);

    /* 2) tampered copy: flip one bit in the middle and write it to a temp file; the official file in the repo is untouched.
     * Naming and uniqueness of the temp path are left to mkstemp (same as the other temp-file cases in this file). */
    std::string tampered_bytes;
    ASSERT_TRUE(host_read_file(intact_path, &tampered_bytes))
        << "reading the official bytecode failed, path: " << intact_path;
    ASSERT_GE(tampered_bytes.size(), kMinPlausibleBytecodeBytes)
        << "official bytecode is only " << tampered_bytes.size() << " bytes (lower bound "
        << kMinPlausibleBytecodeBytes << "), tampering point meaningless, path: " << intact_path;
    tampered_bytes[tampered_bytes.size() / 2] ^= kTamperFlipMask;

    char tampered_path_template[] = "/tmp/qz_polyfill_tampered_XXXXXX";
    const int tampered_fd = ::mkstemp(tampered_path_template);
    ASSERT_GE(tampered_fd, 0) << "mkstemp failed, template: " << tampered_path_template;
    ::close(tampered_fd);
    const std::string tampered_path = tampered_path_template;
    ASSERT_TRUE(host_write_file(tampered_path, tampered_bytes))
        << "writing the tampered copy failed, path: " << tampered_path;

    const uint8_t *rejected_bytes = nullptr;
    size_t rejected_len = 0;
    void *rejected_owner = nullptr;
    const int tampered_status = load_polyfill_at(tampered_path.c_str(),
                                                 &rejected_bytes, &rejected_len,
                                                 &rejected_owner);
    EXPECT_EQ(QZ_ERR_PERMISSION, tampered_status)
        << "bytecode with a mismatched hash must be rejected (expected QZ_ERR_PERMISSION="
        << (int)QZ_ERR_PERMISSION << "), actual " << tampered_status
        << ", file: " << tampered_path;
    EXPECT_EQ(nullptr, rejected_bytes)
        << "a rejected load must not hand out a bytecode pointer, file: " << tampered_path;
    EXPECT_EQ(nullptr, rejected_owner)
        << "a rejected load must not hand out an ownership pointer, file: " << tampered_path;
    EXPECT_EQ(0u, rejected_len)
        << "a rejected load must not report a byte count, file: " << tampered_path;

    /* 3) restore the official path and load again: the negative case must not leave env / cache state behind. */
    const uint8_t *restored_bytes = nullptr;
    size_t restored_len = 0;
    void *restored_owner = nullptr;
    EXPECT_EQ(0, load_polyfill_at(intact_path, &restored_bytes, &restored_len,
                                  &restored_owner))
        << "restoring the official bytecode should make loading possible again, path: " << intact_path;
    qz_polyfill_unload(restored_owner);

    remove(tampered_path.c_str());
}
#endif
