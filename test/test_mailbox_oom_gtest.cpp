// Outbound mailbox OOM visibility test (qz_out_report_oom and the fault injector in src/msg/msgq.c)
//
// The outbound mailbox is unbounded: it keeps growing as long as the host does not drain, until malloc fails. This path **must not
// be silent** -- a silent drop leaves an unmarked hole in the stream the host sees; the host neither knows a message is missing,
// nor which one, nor how to fetch it. So when qz_out_push fails to allocate it must inject one
// fixed-size marker frame into the stream ({"type":"error","error":"mailbox-alloc-failed",...}).
//
// Really exhausting memory is not a reproducible test technique, so we use the per-rt test hook qz_test_mailbox_fault:
// it makes the **main** allocation of the next N pushes fail without affecting the marker frame's own allocation. Deliberately no env
// switch -- that would leave a master switch for silent message dropping in the production library, and multiple rts in one process would share the quota
// (only one injection per process, so the second injection case would silently do nothing).
//
// This file covers three things, all required:
//   1. the injection point really fails, and the marker frame lands in the mailbox (not a silent hole);
//   2. the injection fires **exactly N times**. This one was added later: testing only N=1 completely hides a
//      bug that mixes the "uninitialized sentinel" and the "remaining quota" in one variable and misreads -1 (0 after fetch_sub)
//      as the sentinel, dropping messages forever (it shows up as one drop every N+1, silently). Only N=3
//      exposes it: before the fix you get 888888468888884..., after it XXX.........
//   3. it recovers after the injection is exhausted -- not "one failure and it is broken forever".
//
// Draining always uses qz_recv_message directly rather than host_wait_msg from test_host.h: that
// shim carries eval pairing semantics and drops all frames starting with `{"type":"error` on timeout cleanup
// -- which is exactly the marker frame's literal. Through the shim, as soon as the reply arrives after the budget, the test reports
// "OOM left no marker on the stream" with an empty string attached: the frame is in the stream, but the diagnostic says it is not.

#include "test_host.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

static int64_t now_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

namespace {

const char kEcho[] = "onmessage = function (e) { postMessage(e.data); };";

HostCtx *host_create_echo() {
    auto *h = new HostCtx();
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = kEcho;
    h->rt = qz_create(&cfg);
    if (!h->rt) { delete h; return nullptr; }
    return h;
}

// Drain the mailbox: qz_recv_message directly (not host_wait_msg, see the file header).
// per_wait_ms is the wait for **each** message, not just the first: the JS side echoes asynchronously, so after sending several,
// the first one or two arrive early; giving only the first a budget and then polling would never get the later ones
// because the JS thread has not finished echoing (it shows up as "only 2/8 received" -- indistinguishable from lost delivery or a short wait).
// budget_ms is the overall cap, so the failure path does not drain forever.
std::string drain(qz_t *rt, int per_wait_ms, int budget_ms = 5000) {
    std::string all;
    int64_t deadline = now_ms() + budget_ms;
    for (;;) {
        char *json = nullptr;
        size_t len = 0;
        int wait = (int)(deadline - now_ms());
        if (wait <= 0) break;
        if (wait > per_wait_ms) wait = per_wait_ms;
        if (qz_recv_message(rt, &json, &len, wait) != 0) break;
        all.append(json, len);
        qz_free_message(json);
        if (all.size() > (1u << 20)) break;   // fallback: do not let the failure path drain forever
    }
    return all;
}

long count_of(const std::string &s, const char *needle) {
    long n = 0;
    for (size_t at = s.find(needle); at != std::string::npos;
         at = s.find(needle, at + 1))
        n++;
    return n;
}

// The injected quota must be cleared unconditionally: an early return from ASSERT_* never reaches later cleanup,
// and leftover quota would make later cases fail with misleading symptoms. The scope is per-rt, so several injection
// cases can coexist in one process -- exactly what a process-wide global + env could not do.
//
// **Destruction must precede host_destroy**: the guard holds a raw qz_t*, and the last step of qz_destroy inside
// host_destroy is free(rt). If the guard is declared at the outer function level, it is destructed after the free,
// so the qz_test_mailbox_fault(rt, 0) in its destructor is a write to freed memory
// (ASAN: heap-use-after-free @ qz_test_mailbox_fault <- ~FaultGuard).
// That is why every case below puts the guard in an inner {}, so it always dies before host_destroy.
// Do not hoist it out "to save a brace level" -- that is exactly the original bug.
struct FaultGuard {
    FaultGuard(qz_t *rt, int n) : rt_(rt) { qz_test_mailbox_fault(rt_, n); }
    ~FaultGuard() { qz_test_mailbox_fault(rt_, 0); }
    qz_t *rt_;
};

}  // namespace

// 1. inject once -> that postMessage's outbound frame is lost, but a marker frame must appear in the mailbox;
//    afterwards messages arrive normally (not "one failure and it is broken forever").
TEST(mailbox_oom, dropped_message_is_marked_not_silent) {
    HostCtx *h = host_create_echo();
    ASSERT_NE(nullptr, h);
    {
        FaultGuard g(h->rt, 1);

        // The qz_out_push of this echo frame is knocked out by the injection.
        ASSERT_EQ(0, qz_post_message(h->rt, "{\"n\":1}", 7));
        std::string seen = drain(h->rt, 200);

        EXPECT_NE(std::string::npos, seen.find("mailbox-alloc-failed"))
            << "OOM left no marker on the stream (the host would see an unmarked hole): " << seen;
        EXPECT_NE(std::string::npos, seen.find("\"type\":\"error\"")) << seen;
        // What was dropped is the echo frame itself -- the marker frame does not impersonate it.
        EXPECT_EQ(std::string::npos, seen.find("{\"n\":1}")) << seen;

        ASSERT_EQ(0, qz_post_message(h->rt, "{\"n\":2}", 7));
        std::string after = drain(h->rt, 200);
        EXPECT_NE(std::string::npos, after.find("{\"n\":2}"))
            << "messages should still be delivered normally after the injection is exhausted: " << after;
    }   // <- the guard must die here, before host_destroy below (see the FaultGuard comment)
    host_destroy(h);
}

// 2. the injection fires **exactly N times**. Before the fix (sentinel and quota sharing one variable) this dropped messages forever,
//    now there must be exactly N markers and everything normal afterwards.
TEST(mailbox_oom, injects_exactly_n_times) {
    const int kN = 3;
    HostCtx *h = host_create_echo();
    ASSERT_NE(nullptr, h);
    {
        FaultGuard g(h->rt, kN);

        // Send a few more: the injected quota is 3, so there must never be a 4th marker.
        for (int i = 1; i <= 8; i++) {
            char m[32];
            int n = snprintf(m, sizeof m, "{\"n\":%d}", i);
            ASSERT_EQ(0, qz_post_message(h->rt, m, (size_t)n));
        }
        std::string seen = drain(h->rt, 200);

        EXPECT_EQ(kN, count_of(seen, "mailbox-alloc-failed"))
            << "3 injections should leave exactly 3 markers (more than 3 = the quota reset to infinite dropping, "
               "fewer than 3 = the quota was consumed early by another path): " << seen;
        // After the quota runs out the other 5 must arrive normally.
        EXPECT_NE(std::string::npos, seen.find("{\"n\":8}"))
            << "message delivery should recover after the injection is exhausted: " << seen;
    }   // <- the guard dies before host_destroy (see the FaultGuard comment)
    host_destroy(h);
}

// 4. **the consumption contract promised by the docs** -- this verifies the **behavior** of the consumption loop in the
//    "mailbox" section of docs/{,zh/}c-api/runtime.md, not just that it compiles (the docs gate only guarantees compilation).
//
//    The docs promise three things, all required:
//      a) library error frames (`{"type":"error"}`) must be **recognized and skipped**, not treated as your own protocol;
//      b) on seeing one you **must not break** -- normal messages may follow;
//      c) the three states of `qz_recv_message` must be judged separately (0 got one / 1 timeout / -1 error);
//         treating -1 as "no more messages" silently processes fewer messages.
//    No test had ever executed these three before, and they are exactly what hosts copy.
TEST(mailbox_oom, documented_consumption_loop_holds) {
    HostCtx *h = host_create_echo();
    ASSERT_NE(nullptr, h);
    {
        // Inject once: the first echo frame is replaced by the marker frame.
        FaultGuard g(h->rt, 1);
        for (int i = 1; i <= 3; i++) {
            char m[32];
            int n = snprintf(m, sizeof m, "{\"n\":%d}", i);
            ASSERT_EQ(0, qz_post_message(h->rt, m, (size_t)n));
        }

        // Below is the consumption loop the docs give hosts, shaped to match the docs' three points (a)(b)(c) one by one.
        std::vector<std::string> normal;
        int errors = 0;
        int64_t deadline = now_ms() + 3000;
        for (;;) {
            char *json = nullptr;
            size_t len = 0;
            int rr = qz_recv_message(h->rt, &json, &len, (int)(deadline - now_ms()) > 0
                                                      ? (int)(deadline - now_ms()) : 1);
            if (rr < 0) {                    // (c) error: not "no messages"
                free(json);
                FAIL() << "the documented loop treated -1 (error) as \"no messages\" -- exactly what this guards against";
            }
            if (rr == 1) break;              // timeout: the normal exit condition
            std::string f(json, len);
            qz_free_message(json);
            if (f.find("\"type\":\"error\"") != std::string::npos) {
                errors++;                    // (a)(b) recognize and skip, **do not break**
                continue;
            }
            normal.push_back(f);
            if (now_ms() >= deadline) break;
        }

        EXPECT_EQ(1, errors) << "exactly 1 library error frame should be seen: " << normal.size();
        // The essence of (b): normal messages **after** the marker frame must still arrive, in order.
        ASSERT_GE(normal.size(), 2u)
            << "messages after the marker frame must keep arriving (the docs promise not to break)";
        EXPECT_EQ(std::string("{\"n\":2}"), normal[0]) << normal[0];
        EXPECT_EQ(std::string("{\"n\":3}"), normal[1]) << normal[1];
    }   // the guard dies before host_destroy
    host_destroy(h);
}

// 3. with no injection not a single marker frame should appear (otherwise the marker logic misfires and pollutes the normal stream).
TEST(mailbox_oom, no_marker_without_injection) {
    HostCtx *h = host_create_echo();
    ASSERT_NE(nullptr, h);
    ASSERT_EQ(0, qz_post_message(h->rt, "{\"n\":7}", 7));
    std::string seen = drain(h->rt, 200);
    EXPECT_NE(std::string::npos, seen.find("{\"n\":7}")) << seen;
    EXPECT_EQ(std::string::npos, seen.find("mailbox-alloc-failed")) << seen;
    host_destroy(h);
}
