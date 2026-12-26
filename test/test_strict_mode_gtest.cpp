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

// Create a strict (sandbox_root non-empty) or default (nullptr) runtime.
HostCtx *host_create_strict(const char *sandbox_root) {
    auto *h = new HostCtx();
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = kTestBootstrap;
    if (sandbox_root) {
        cfg.strict_mode = 1;
        cfg.sandbox_root = sandbox_root;
    }
    h->rt = qz_create(&cfg);
    if (!h->rt) { delete h; return nullptr; }
    return h;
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