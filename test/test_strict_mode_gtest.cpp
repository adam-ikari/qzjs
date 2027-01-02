// test_strict_mode_gtest.cpp -- strict mode (safe-run untrusted script) regression.
//
// Strict mode is a security boundary: fs is confined to a root (sandbox_root) + relative paths rejected + default mode unaffected.
// The decision happens in bridge_validate_path in bridge.c (pure libc realpath prefix check, not depending on
// uv), so it is testable under the mock_libuv build -- out-of-root paths reject before the Promise is built and never reach
// the uv stub; in-root paths go all the way through the stub resolve. Each case has a "same path, non-strict" control.
//
// Uses host_eval + a globalThis flag + host_poll_until_value (the same convention as the polyfill
// tests): a synchronous throw inside the async wrapper shows up as a rejection.
#include "test_host.h"
#include <cstdlib>
#include <string>
#include <unistd.h>
#include <sys/stat.h>

namespace {

std::string g_sandbox;   /* mkdtemp sandbox root (no symlinks under /tmp) */
std::string g_outside;   /* decoy file outside the root (absolute path) */

void mk_sandbox() {
    char tpl[] = "/tmp/qzjs_strict_XXXXXX";
    char *d = mkdtemp(tpl);
    EXPECT_NE(nullptr, d);
    if (!d) return;
    g_sandbox = d;
    mkdir((g_sandbox + "/sub").c_str(), 0700);
    FILE *f = fopen((g_sandbox + "/inside.txt").c_str(), "w");
    if (f) { fputs("inside\n", f); fclose(f); }
    g_outside = g_sandbox + "_outside.txt";
    f = fopen(g_outside.c_str(), "w");
    if (f) { fputs("SECRET\n", f); fclose(f); }
    /* The worker script itself must live inside the sandbox: under strict the
     * Worker constructor's script load goes through the same fs gate. */
    FILE *src = fopen(TEST_DIR "/worker_strict_fs.js", "r");
    FILE *dst = src ? fopen((g_sandbox + "/worker.js").c_str(), "w") : nullptr;
    if (src && dst) {
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, src)) > 0) fwrite(buf, 1, n, dst);
    }
    if (src) fclose(src);
    if (dst) fclose(dst);
}

void rm_sandbox() {
    if (g_sandbox.empty()) return;
    unlink((g_sandbox + "/inside.txt").c_str());
    unlink((g_sandbox + "/worker.js").c_str());
    rmdir((g_sandbox + "/sub").c_str());
    unlink(g_outside.c_str());
    rmdir(g_sandbox.c_str());
    g_sandbox.clear();
    g_outside.clear();
}

// Create a strict runtime with an explicit fs allowlist (NULL/empty denies all).
HostCtx *host_create_strict_allow(const char *const *allowlist) {
    auto *h = new HostCtx();
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = kTestBootstrap;
    cfg.strict_mode = 1;
    cfg.fs_allowlist = allowlist;
    h->rt = qz_create(&cfg);
    if (!h->rt) { delete h; return nullptr; }
    return h;
}

// Create a strict runtime with a net allowlist (NULL/empty denies all network).
HostCtx *host_create_strict_net(const char *const *net) {
    auto *h = new HostCtx();
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = kTestBootstrap;
    cfg.strict_mode = 1;
    cfg.net_allowlist = net;
    h->rt = qz_create(&cfg);
    if (!h->rt) { delete h; return nullptr; }
    host_test_install_internal_pal(h);
    return h;
}

// Create a strict (sandbox_root non-empty) or default (nullptr) runtime.
HostCtx *host_create_strict(const char *sandbox_root) {
    if (!sandbox_root) {
        auto *h = new HostCtx();
        qz_config_t cfg;
        qz_config_init(&cfg);
        cfg.initial_script = kTestBootstrap;
        h->rt = qz_create(&cfg);
        if (!h->rt) { delete h; return nullptr; }
        return h;
    }
    const char *allow[2] = { sandbox_root, nullptr };
    return host_create_strict_allow(allow);
}

// Issue one readFile(path) and wait for it to settle into the expected class. 'ok' = passed fs validation
// (landed in the uv stub resolve), rej = rejected by the fs layer. Under mock, uv does not really read the disk, so
// we only observe whether the validation layer lets it through -- which is exactly what strict mode asserts.
bool fs_read_expect(HostCtx *h, const std::string &path, const char *expected) {
    std::string out;
    std::string code = "globalThis._sc='pending'; qzjs.fs.readFile(" +
        JSON_string(path.c_str()) +
        ").then(function(){ globalThis._sc='ok'; },"
        " function(){ globalThis._sc='rej'; }); 0";
    if (!host_eval(h, code.c_str(), &out)) return false;
    std::string v;
    return host_poll_until_value(h, "_sc", expected, &v);
}

// Run one fs read inside a thread worker and return the worker's verdict
// ('ok' or 'rej:<name>'). The worker is a separate qz_t; strict confinement
// must hold there too, otherwise `new Worker()` is a way out of the sandbox.
bool worker_fs_read(HostCtx *h, const std::string &path, std::string *out) {
    std::string code =
        "globalThis.w = new Worker('file://" + g_sandbox + "/worker.js');\n"
        "w.onmessage = function(e){ postMessage({w: e.data}); };\n"
        "w.onerror = function(e){ postMessage({w: 'worker-error:' + (e && e.message)}); };\n"
        "w.postMessage(" + JSON_string(path.c_str()) + ");\n"
        "'started'";
    std::string ack;
    if (!host_eval(h, code.c_str(), &ack)) return false;
    return host_wait_msg(h, out);
}

}  // namespace

class StrictModeTest : public ::testing::Test {
protected:
    HostCtx *h = nullptr;
    void SetUp() override {
        if (g_sandbox.empty()) mk_sandbox();
        h = host_create_strict(g_sandbox.c_str());
        ASSERT_NE(nullptr, h);
    }
    void TearDown() override { host_destroy(h); rm_sandbox(); }
};

// In-root absolute path -> passes validation (resolves to the uv stub).
TEST_F(StrictModeTest, InRootPathAllowed) {
    ASSERT_TRUE(fs_read_expect(h, g_sandbox + "/inside.txt", "ok"))
        << "in-root absolute path must pass strict validation";
}

// Out-of-root absolute path -> rejected under strict (the core strict-mode assertion).
TEST_F(StrictModeTest, AbsoluteEscapeDenied) {
    ASSERT_TRUE(fs_read_expect(h, g_outside, "rej"))
        << "root-external absolute path must be denied";
}

// Worker boundary: the worker runtime is a fresh qz_t, so the parent's strict
// configuration must be copied into it explicitly. In-root stays allowed...
TEST_F(StrictModeTest, WorkerInRootPathAllowed) {
    std::string out;
    ASSERT_TRUE(worker_fs_read(h, g_sandbox + "/inside.txt", &out)) << out;
    EXPECT_NE(std::string::npos, out.find("\"w\":\"ok\"")) << "got: " << out;
}

// ...and an out-of-root read from inside the worker is still denied. Without
// the inheritance this is 'ok' -- a sandbox escape through `new Worker()`.
TEST_F(StrictModeTest, WorkerAbsoluteEscapeDenied) {
    std::string out;
    ASSERT_TRUE(worker_fs_read(h, g_outside, &out)) << out;
    EXPECT_NE(std::string::npos, out.find("\"w\":\"rej")) << "got: " << out;
}

// ".." 逃逸 → 拒绝（既有基线防护，strict 下同样拒）。
TEST_F(StrictModeTest, DotDotEscapeDenied) {
    ASSERT_TRUE(fs_read_expect(h, g_sandbox + "/../" + g_outside, "rej"));
}

// Relative path -> rejected under strict (downstream resolves against CWD; the validation layer does not second-guess it as root-relative).
TEST_F(StrictModeTest, RelativePathDenied) {
    ASSERT_TRUE(fs_read_expect(h, "inside.txt", "rej"))
        << "relative path must be denied in strict mode";
}

// In default (trusted) mode the same out-of-root path is not rejected by the fs gate -- the gate must not harm the host.
TEST_F(StrictModeTest, DefaultModeUnaffected) {
    host_destroy(h);
    h = host_create_strict(nullptr);
    ASSERT_NE(nullptr, h);
    ASSERT_TRUE(fs_read_expect(h, g_outside, "ok"))
        << "default mode must not gate fs";
}

// A file entry allows only that exact file, not siblings in the same directory.
TEST_F(StrictModeTest, FileAllowlistExactOnly) {
    host_destroy(h);
    std::string allowed = g_sandbox + "/inside.txt";
    const char *allow[2] = { allowed.c_str(), nullptr };
    h = host_create_strict_allow(allow);
    ASSERT_NE(nullptr, h);
    ASSERT_TRUE(fs_read_expect(h, g_sandbox + "/inside.txt", "ok"));
    ASSERT_TRUE(fs_read_expect(h, g_sandbox + "/worker.js", "rej"));
}

// A directory entry allows its subtree, not siblings and not prefix lookalikes.
TEST_F(StrictModeTest, DirectoryAllowlistBoundary) {
    mkdir((g_sandbox + "/sub").c_str(), 0700);
    FILE *f = fopen((g_sandbox + "/sub/nested.txt").c_str(), "w");
    if (f) { fputs("nested\n", f); fclose(f); }
    host_destroy(h);
    std::string allowed = g_sandbox + "/sub";
    const char *allow[2] = { allowed.c_str(), nullptr };
    h = host_create_strict_allow(allow);
    ASSERT_NE(nullptr, h);
    ASSERT_TRUE(fs_read_expect(h, g_sandbox + "/sub/nested.txt", "ok"));
    ASSERT_TRUE(fs_read_expect(h, g_sandbox + "/inside.txt", "rej"));
    unlink((g_sandbox + "/sub/nested.txt").c_str());
}

// No fs_allowlist means deny-all in strict mode (not "allow the old sandbox_root").
TEST_F(StrictModeTest, EmptyAllowlistDeniesAll) {
    host_destroy(h);
    h = host_create_strict_allow(nullptr);
    ASSERT_NE(nullptr, h);
    ASSERT_TRUE(fs_read_expect(h, g_sandbox + "/inside.txt", "rej"));
}

// localStorage persistence path follows the same strict fs allowlist.
TEST_F(StrictModeTest, LocalStoragePathAllowlisted) {
    host_destroy(h);
    std::string allowed = g_sandbox;
    std::string lsfile = g_sandbox + "/localstorage.json";
    const char *allow[2] = { allowed.c_str(), nullptr };
    setenv("QZ_LOCALSTORAGE_FILE", lsfile.c_str(), 1);
    h = host_create_strict_allow(allow);
    ASSERT_NE(nullptr, h);
    std::string v;
    ASSERT_TRUE(host_value(h, "typeof localStorage", &v));
    unsetenv("QZ_LOCALSTORAGE_FILE");
    EXPECT_EQ("object", v);
    unlink(lsfile.c_str());
}

TEST_F(StrictModeTest, LocalStoragePathOutsideDenied) {
    host_destroy(h);
    std::string allowed = g_sandbox;
    const char *allow[2] = { allowed.c_str(), nullptr };
    setenv("QZ_LOCALSTORAGE_FILE", g_outside.c_str(), 1);
    h = host_create_strict_allow(allow);
    ASSERT_NE(nullptr, h);
    std::string v;
    ASSERT_TRUE(host_value(h, "typeof localStorage", &v));
    unsetenv("QZ_LOCALSTORAGE_FILE");
    EXPECT_EQ("undefined", v);
}

// Production runtimes must not expose the internal pal object.
TEST(InternalExposureTest, NativeGlobalAbsent) {
    HostCtx h;
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = kTestBootstrap;
    h.rt = qz_create(&cfg);
    ASSERT_NE(nullptr, h.rt);
    std::string v;
    ASSERT_TRUE(host_value(&h, "typeof __native__ + ',' + typeof __native_inject__", &v));
    EXPECT_EQ("undefined,undefined", v);
    ASSERT_TRUE(host_value(&h,
        "Object.getOwnPropertyNames(globalThis).filter(function(n){ return n.indexOf('__qz_') === 0; }).length", &v));
    EXPECT_EQ("0", v);
    qz_destroy(h.rt);
}

// All sync fs entry points share the strict allowlist: write/open/rename/mkdir pass
// inside, reject outside, and a symlink escaping the allowlist is rejected.
TEST_F(StrictModeTest, StrictFsWriteOpenCreateAndSymlinkEscape) {
    host_destroy(h);
    std::string allowed = g_sandbox;
    const char *allow[2] = { allowed.c_str(), nullptr };
    h = host_create_strict_allow(allow);
    ASSERT_NE(nullptr, h);

    std::string v;
    std::string inside = g_sandbox + "/created.txt";
    std::string outside = g_outside + ".write.txt";
    std::string newdir = g_sandbox + "/newdir";
    std::string escaped = g_sandbox + "/escape.txt";
    ASSERT_EQ(0, symlink(g_outside.c_str(), escaped.c_str()));

    std::string code =
        "var r=[]; try { qzjs.fs.writeFileSync(" + JSON_string(inside.c_str()) + ",'ok'); r.push('write-ok'); } catch(e) { r.push('write-'+e.name); } "
        "try { var fd=qzjs.fs.openSync(" + JSON_string(inside.c_str()) + ",'r'); qzjs.fs.closeSync(fd); r.push('open-ok'); } catch(e) { r.push('open-'+e.name); } "
        "try { qzjs.fs.mkdirSync(" + JSON_string(newdir.c_str()) + "); r.push('mkdir-ok'); } catch(e) { r.push('mkdir-'+e.name); } "
        "try { qzjs.fs.renameSync(" + JSON_string(inside.c_str()) + "," + JSON_string((g_sandbox + "/renamed.txt").c_str()) + "); r.push('ren-ok'); } catch(e) { r.push('ren-'+e.name); } "
        "try { qzjs.fs.writeFileSync(" + JSON_string(outside.c_str()) + ",'no'); r.push('outside-write'); } catch(e) { r.push('outside-'+e.name); } "
        "try { qzjs.fs.openSync(" + JSON_string(outside.c_str()) + ",'r'); r.push('outside-open'); } catch(e) { r.push('outsideopen-'+e.name); } "
        "try { qzjs.fs.readFileSync(" + JSON_string(escaped.c_str()) + "); r.push('link-read'); } catch(e) { r.push('link-'+e.name); } "
        "JSON.stringify(r)";
    ASSERT_TRUE(host_value(h, code.c_str(), &v));
    EXPECT_NE(std::string::npos, v.find("write-ok")) << v;
    EXPECT_NE(std::string::npos, v.find("open-ok")) << v;
    EXPECT_NE(std::string::npos, v.find("mkdir-ok")) << v;
    EXPECT_NE(std::string::npos, v.find("ren-ok")) << v;
    EXPECT_NE(std::string::npos, v.find("outside-TypeError")) << v;
    EXPECT_NE(std::string::npos, v.find("outsideopen-TypeError")) << v;
    EXPECT_NE(std::string::npos, v.find("link-TypeError")) << v;
    unlink(escaped.c_str());
    unlink((g_sandbox + "/renamed.txt").c_str());
    unlink(inside.c_str());
    rmdir(newdir.c_str());
}

// A dangling symlink inside the allowlist must not let a write escape: realpath
// fails (target missing) but open(O_CREAT) follows the link outside.
TEST_F(StrictModeTest, DanglingSymlinkWriteDenied) {
    host_destroy(h);
    std::string allowed = g_sandbox;
    const char *allow[2] = { allowed.c_str(), nullptr };
    h = host_create_strict_allow(allow);
    ASSERT_NE(nullptr, h);

    std::string dangling = g_sandbox + "/dangling.txt";
    std::string outside_new = g_outside + ".dangling";
    unlink(outside_new.c_str());
    ASSERT_EQ(0, symlink(outside_new.c_str(), dangling.c_str()));

    std::string v;
    std::string code =
        "var r=[]; "
        "try { var fd=qzjs.fs.openSync(" + JSON_string(dangling.c_str()) + ",'w'); qzjs.fs.closeSync(fd); r.push('open-w'); } catch(e) { r.push('open-'+e.name); } "
        "try { qzjs.fs.writeFileSync(" + JSON_string(dangling.c_str()) + ",'no'); r.push('write'); } catch(e) { r.push('write-'+e.name); } "
        "try { qzjs.fs.readFileSync(" + JSON_string(dangling.c_str()) + "); r.push('read'); } catch(e) { r.push('read-'+e.name); } "
        "JSON.stringify(r)";
    ASSERT_TRUE(host_value(h, code.c_str(), &v));
    EXPECT_NE(std::string::npos, v.find("open-TypeError")) << v;
    EXPECT_NE(std::string::npos, v.find("write-TypeError")) << v;
    EXPECT_NE(std::string::npos, v.find("read-TypeError")) << v;
    struct stat st;
    EXPECT_NE(0, lstat(outside_new.c_str(), &st)) << "write escaped through dangling symlink";
    unlink(dangling.c_str());
    unlink(outside_new.c_str());
}

// ── Strict-mode network gate ──

TEST(StrictNetMatchTest, EntryMatchingRules) {
    qz_t rt = {};
    char e1[] = "api.example.com:443";
    char e2[] = "*.example.org:8443";
    char e3[] = "127.0.0.1:8080";
    char *list[] = { e1, e2, e3, nullptr };
    rt.config.strict_mode = 1;
    rt.strict_net_allow = list;
    EXPECT_EQ(1, qz_net_allowed(&rt, "api.example.com", 443));
    EXPECT_EQ(1, qz_net_allowed(&rt, "API.Example.COM", 443));
    EXPECT_EQ(1, qz_net_allowed(&rt, "api.example.com.", 443));
    EXPECT_EQ(0, qz_net_allowed(&rt, "api.example.com", 80));
    EXPECT_EQ(0, qz_net_allowed(&rt, "evil.example.com", 443));
    EXPECT_EQ(1, qz_net_allowed(&rt, "127.0.0.1", 8080));
    EXPECT_EQ(1, qz_net_allowed(&rt, "a.example.org", 8443));
    EXPECT_EQ(1, qz_net_allowed(&rt, "a.b.example.org", 8443));
    EXPECT_EQ(0, qz_net_allowed(&rt, "example.org", 8443));
    EXPECT_EQ(0, qz_net_allowed(&rt, "badexample.org", 8443));
    EXPECT_EQ(0, qz_net_allowed(&rt, ".example.org", 8443));

    rt.config.strict_mode = 0;
    EXPECT_EQ(1, qz_net_allowed(&rt, "anything.example", 1)) << "non-strict must not gate";

    rt.config.strict_mode = 1;
    rt.strict_net_allow = nullptr;
    EXPECT_EQ(0, qz_net_allowed(&rt, "api.example.com", 443)) << "NULL allowlist denies all";

    char e4[] = "api.example.com";
    char e5[] = "api.example.com:0";
    char e6[] = "api.example.com:44x";
    char *bad[] = { e4, e5, e6, nullptr };
    rt.strict_net_allow = bad;
    EXPECT_EQ(0, qz_net_allowed(&rt, "api.example.com", 443)) << "malformed entries fail closed";
}

TEST_F(StrictModeTest, StrictHttpRequestDeniedByDefault) {
    host_destroy(h);
    h = host_create_strict_net(nullptr);
    ASSERT_NE(nullptr, h);
    std::string v;
    ASSERT_TRUE(host_value(h,
        "try { __native__.httpRequest('http://api.example.com/data','GET','{}',null); 'allowed'; }"
        " catch (e) { 'denied:' + e.name + ':' + (e.message.indexOf('strict net_allowlist') >= 0); }", &v));
    EXPECT_EQ("denied:TypeError:true", v);
}

TEST_F(StrictModeTest, StrictHttpRequestPortMismatchDenied) {
    host_destroy(h);
    char entry[] = "api.example.com:80";
    char *list[] = { entry, nullptr };
    h = host_create_strict_net(list);
    ASSERT_NE(nullptr, h);
    std::string v;
    ASSERT_TRUE(host_value(h,
        "try { __native__.httpRequest('http://api.example.com:81/data','GET','{}',null); 'allowed'; }"
        " catch (e) { 'denied:' + e.name; }", &v));
    EXPECT_EQ("denied:TypeError", v);
}

TEST_F(StrictModeTest, StrictHttpRequestAllowedByNetAllowlist) {
    host_destroy(h);
    char entry[] = "api.example.com:80";
    char *list[] = { entry, nullptr };
    h = host_create_strict_net(list);
    ASSERT_NE(nullptr, h);
    const char *resp =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/plain\r\n"
        "Content-Length: 2\r\n"
        "\r\n"
        "ok";
    ASSERT_EQ(0, mock_tcp_respond(&h->rt->loop, resp, strlen(resp)));
    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _nr = 'pending';"
        "__native__.httpRequest('http://api.example.com/data','GET','{}',null)"
        ".then(function(d){ _nr = 'ok:' + JSON.parse(d).body; }, function(e){ _nr = 'err:' + e; });"
        "0", &out));
    std::string v;
    ASSERT_TRUE(host_poll_until_value(h, "_nr", "ok:ok", &v)) << v;
}

TEST_F(StrictModeTest, StrictFetchRejectsWithGateError) {
    host_destroy(h);
    h = host_create_strict_net(nullptr);
    ASSERT_NE(nullptr, h);
    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var _fr = 'pending';"
        "fetch('http://api.example.com/data').then(function(){ _fr = 'ok'; },"
        "function(e){ _fr = 'err:' + (e && e.name) + ':' + (e && e.message); });"
        "0", &out));
    std::string v;
    ASSERT_TRUE(host_poll_until_value(h, "_fr", "err:TypeError", &v)) << v;
    EXPECT_NE(std::string::npos, v.find("strict net_allowlist")) << v;
}
