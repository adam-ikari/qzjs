/*
 * Cross-process end-to-end check of the heap hard limit
 * (qz_config_t.memory_limit -> JS_SetMemoryLimit).
 *
 * Why this exists: memory_limit only takes effect in the *mainRT process* (that is
 * where the context is created), and under ISOLATED (the default process model) the
 * host process only has a channel stub -- if the limit the host sets through the
 * public struct is not assembled into argv by rt_host.c and restored by rt_main.c,
 * it *silently fails*: JS keeps allocating without bound, no error, no degradation
 * notice. This is the same class of cross-process gap as
 * debug/gc_threshold/random_seed (brain/pages/cross-process-config-audit.md).
 *
 * The static gate (test/config_propagation_check.py) only guarantees the field
 * *name* appears on both sides; it cannot catch value-level failures such as
 * "argv built but the child never parsed it" or "parsed but never stored in
 * config". This program makes value-level assertions on a *real ISOLATED build*:
 *
 *   positive: memory_limit = 64MiB -> a 256MiB ArrayBuffer must *fail* to allocate.
 *   negative control: memory_limit = 0 (unlimited) -> the same expression must
 *         succeed and return 268435456. Different results prove the positive
 *         case's rejection is *really caused by the limit*.
 *   liveness: after the positive case the RT must still answer `1+1` -- otherwise
 *         "no reply" might just mean the RT died, and the positive case would be
 *         meaningless (rejection vs crash must be distinguishable).
 *
 * WARNING: the positive assertion is "an error frame is received": the engine's OOM
 * is a quickjs-ng *uncatchable error* (`is_uncatchable_error`, same class as stack
 * overflow), script try/catch cannot catch it, and the exception reaches the
 * embedder; qzjs inbound dispatch (`qz_dispatch_message`) checks `JS_IsException`
 * after `JS_Call` -> delivers a `{"type":"error","error":"dispatch-failed",
 * "detail":"InternalError: out of memory"}` frame (on double OOM failure it falls
 * back to the static `{"type":"error","error":"out-of-memory"}` frame). This
 * assertion verifies the limit takes effect and that the exception is no longer
 * silently swallowed.
 *
 * Usage: mem_limit_e2e
 *   Must run on a real ISOLATED build (QZ_BUILD_TESTS=OFF + QZ_BUILD_CLI=ON), with
 *   QZ_RT_SERVER pointing at qzjs-rt (see test/test_mem_limit_e2e.sh).
 */

#include <qzjs/qzjs.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;

static void fail(const char *what, const char *detail) {
    fprintf(stderr, "FAIL %s: %s\n", what, detail ? detail : "");
    g_fail = 1;
}

/* onmessage evals an expression and sends the result/exception back to the host as
 * an *object*. Both directions are JSON: the library rejects non-JSON (it replies
 * {"type":"error","error":"bad-json"}), and the host receives e.data as an
 * *already parsed object* (not the raw string). The reply is an object rather than
 * a string -- a string would get another layer of JSON quotes, and the host would
 * see escaped forms like \"ok\":true. */
static const char *kScript =
    "onmessage = function (e) {\n"
    "  var code = e.data.code;\n"
    "  try { postMessage({ok: true, v: String((0, eval)(code))}); }\n"
    "  catch (err) { postMessage({ok: false, e: String(err)}); }\n"
    "};\n";

/* Post one expression and receive one reply (skipping library error frames, no
 * break). 0 = got one, -1 = no reply/timeout. The expressions in both cases contain
 * no " or \, so JSON escaping is unnecessary (an expression with quotes would need
 * escaping first). timeout_ms is generous: "no reply" and "slow reply" must be
 * distinguishable. */
static int eval1(qz_t *rt, const char *code, char *buf, size_t bufsz, int timeout_ms) {
    char msg[256];
    int n = snprintf(msg, sizeof msg, "{\"code\":\"%s\"}", code);
    if (n <= 0 || (size_t)n >= sizeof msg) return -1;
    if (qz_post_message(rt, msg, (size_t)n) != 0) return -1;
    buf[0] = '\0';
    for (;;) {
        char *json = NULL;
        size_t len = 0;
        int r = qz_recv_message(rt, &json, &len, timeout_ms);
        if (r == 1 || r < 0) { qz_free_message(json); return -1; }   /* timeout / error */
        if (strstr(json, "\"type\":\"error\"")) {                    /* library error frame: skip, keep draining */
            qz_free_message(json);
            continue;
        }
        snprintf(buf, bufsz, "%.*s", (int)len, json);
        qz_free_message(json);
        return 0;
    }
}

/* Post one code message (same format as eval1, but no reply is received -- post only). */
static int post_code(qz_t *rt, const char *code) {
    char msg[256];
    int n = snprintf(msg, sizeof msg, "{\"code\":\"%s\"}", code);
    if (n <= 0 || (size_t)n >= sizeof msg) return -1;
    return qz_post_message(rt, msg, (size_t)n);
}

/* Receive one raw message (without skipping error frames). 0 = got one, -1 = timeout/error. */
static int recv_raw(qz_t *rt, char *buf, size_t bufsz, int timeout_ms) {
    char *json = NULL;
    size_t len = 0;
    int r = qz_recv_message(rt, &json, &len, timeout_ms);
    if (r == 1 || r < 0) { qz_free_message(json); return -1; }
    snprintf(buf, bufsz, "%.*s", (int)len, json);
    qz_free_message(json);
    return 0;
}

static qz_t *make_rt(size_t limit) {
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = kScript;
    cfg.memory_limit = limit;
    return qz_create(&cfg);
}

/* 256MiB -- far above the 64MiB limit, and still really allocatable in the negative control. */
static const char *kBig = "new ArrayBuffer(256*1024*1024).byteLength";

int main(void) {
    const size_t kLimit = 64u << 20;      /* 64 MiB */
    char a[512];

    /* -- positive: limit set -> the big allocation must fail -- */
    {
        qz_t *rt = make_rt(kLimit);
        if (!rt) { fail("qz_create(limit=64MiB)", "creation failed"); return 1; }

        if (eval1(rt, "1+1", a, sizeof a, 10000) != 0 ||
            !strstr(a, "\"ok\":true") || !strstr(a, "\"v\":\"2\"")) {
            fail("boot", a[0] ? a : "small eval under the limit got no reply / timed out");
            /* The limit is so small the runtime cannot start -> the test itself is
             * misconfigured; further assertions would be meaningless */
            qz_destroy(rt);
            return 1;
        }

        /* OOM is uncatchable -> it passes through onmessage's try/catch -> bubbles to
         * qz_dispatch_message's JS_Call -> error envelope. It used to be silently
         * swallowed (qz_js_call_cleanup); now an error frame is delivered. */
        if (post_code(rt, kBig) != 0)
            fail("big-alloc(limited) post failed", "");
        else if (recv_raw(rt, a, sizeof a, 5000) != 0)
            fail("big-alloc(limited) no reply -- expected an error frame", a);
        else if (!strstr(a, "\"type\":\"error\""))
            fail("big-alloc(limited) reply is not an error frame", a);
        else if (!strstr(a, "out of memory") && !strstr(a, "out-of-memory"))
            fail("big-alloc(limited) error frame carries no OOM info", a);

        /* Liveness: no reply must really mean "rejected", not "RT died". */
        if (eval1(rt, "1+1", a, sizeof a, 10000) != 0 || !strstr(a, "\"v\":\"2\""))
            fail("big-alloc(limited) RT unresponsive afterwards (rejection vs crash not distinguished)", a);
        qz_destroy(rt);
    }

    /* -- negative control: no limit -> the same expression must succeed -- */
    {
        qz_t *rt = make_rt(0);
        if (!rt) { fail("qz_create(no limit)", "creation failed"); return 1; }

        if (eval1(rt, kBig, a, sizeof a, 10000) != 0)
            fail("big-alloc(unlimited)", "no reply/timeout");
        else if (!strstr(a, "\"ok\":true") || !strstr(a, "\"v\":\"268435456\""))
            fail("big-alloc(unlimited) should succeed (negative control -- the positive rejection must really be caused by the limit)", a);
        qz_destroy(rt);
    }

    if (g_fail) return 1;
    printf("PASS: heap hard limit -- memory_limit=64MiB takes effect across the ISOLATED process boundary"
           " (256MiB allocation rejected and RT still alive); the same allocation succeeds with no limit\n");
    return 0;
}
