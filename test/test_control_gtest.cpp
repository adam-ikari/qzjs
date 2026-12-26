// test_control_gtest.cpp -- CTL-0 control-plane in-process baseline test
// Verifies the core contracts of qz_control / qz_control_dispatch:
// eval/inspect/metrics ops, exception handling, OFF-mode rejection, unknown op, timeout reclamation.
#include "test_host.h"

#include <atomic>
#include <cstring>
#include <thread>
#include <cstdio>
#include <cstdlib>   /* atoll */
#include <unistd.h>

// Host factory with the control plane enabled (control_plane=IN_PROC).
// Same as host_create, but cfg.control_plane = QZ_CONTROL_IN_PROC.
static HostCtx *host_create_ctl() {
    auto *h = new HostCtx();
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = kTestBootstrap;
    cfg.control_plane = QZ_CONTROL_IN_PROC;
    h->rt = qz_create(&cfg);
    if (!h->rt) { delete h; return nullptr; }
    return h;
}

// Control-mode runtime with a custom initial_script (the interrupt-effect group needs a busy-wait script)
static HostCtx *host_create_ctl_with_script(const char *script) {
    auto *h = new HostCtx();
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = script;
    cfg.control_plane = QZ_CONTROL_IN_PROC;
    h->rt = qz_create(&cfg);
    if (!h->rt) { delete h; return nullptr; }
    return h;
}

// 1. eval succeeds -> ok:true + result
TEST(control_, eval_ok) {
    HostCtx *h = host_create_ctl();
    ASSERT_NE(nullptr, h);
    EXPECT_EQ(0, host_control(h, ctl_eval_json("c1", "1+1")));
    std::string out;
    ASSERT_TRUE(host_wait_ctl(h, "c1", &out)) << out;
    EXPECT_NE(std::string::npos, out.find("\"ok\":true")) << out;
    EXPECT_NE(std::string::npos, out.find("\"result\":2")) << out;
    host_destroy(h);
}

// 2. eval throws -> ok:false + code:JS_EXCEPTION + error contains the exception text
TEST(control_, eval_exception) {
    HostCtx *h = host_create_ctl();
    ASSERT_NE(nullptr, h);
    EXPECT_EQ(0, host_control(h, ctl_eval_json("c2", "throw new Error('boom')")));
    std::string out;
    ASSERT_TRUE(host_wait_ctl(h, "c2", &out)) << out;
    EXPECT_NE(std::string::npos, out.find("\"ok\":false")) << out;
    EXPECT_NE(std::string::npos, out.find("\"code\":\"JS_EXCEPTION\"")) << out;
    EXPECT_NE(std::string::npos, out.find("boom")) << out;
    host_destroy(h);
}

// 3. inspect succeeds -> ok:true + json field (the JSON-serialized result)
TEST(control_, inspect_ok) {
    HostCtx *h = host_create_ctl();
    ASSERT_NE(nullptr, h);
    std::string cmd = std::string(R"({"op":"inspect","correl":"c3","expr":)") +
                      JSON_string("({a:1,b:'x'})") + "}";
    EXPECT_EQ(0, host_control(h, cmd));
    std::string out;
    ASSERT_TRUE(host_wait_ctl(h, "c3", &out)) << out;
    EXPECT_NE(std::string::npos, out.find("\"ok\":true")) << out;
    EXPECT_NE(std::string::npos, out.find("\"json\"")) << out;
    host_destroy(h);
}

// 4. metrics succeeds -> ok:true + runtime statistics fields
TEST(control_, metrics_ok) {
    HostCtx *h = host_create_ctl();
    ASSERT_NE(nullptr, h);
    EXPECT_EQ(0, host_control(h, R"({"op":"metrics","correl":"c4"})"));
    std::string out;
    ASSERT_TRUE(host_wait_ctl(h, "c4", &out)) << out;
    EXPECT_NE(std::string::npos, out.find("\"ok\":true")) << out;
    EXPECT_NE(std::string::npos, out.find("\"heap_bytes\"")) << out;
    EXPECT_NE(std::string::npos, out.find("\"ctx_count\"")) << out;
    EXPECT_NE(std::string::npos, out.find("\"worker_count\"")) << out;
    host_destroy(h);
}

// 5. OFF mode: qz_control always returns -1 (not queued, no receipt)
TEST(control_, off_rejected) {
    HostCtx *h = host_create();   // default control_plane=OFF
    ASSERT_NE(nullptr, h);
    EXPECT_EQ(-1, host_control(h, R"({"op":"metrics","correl":"c5"})"));
    host_destroy(h);
}

// 6. unknown op -> ok:false + code:UNKNOWN_CMD
TEST(control_, unknown_op) {
    HostCtx *h = host_create_ctl();
    ASSERT_NE(nullptr, h);
    EXPECT_EQ(0, host_control(h, R"({"op":"bogus","correl":"c6"})"));
    std::string out;
    ASSERT_TRUE(host_wait_ctl(h, "c6", &out)) << out;
    EXPECT_NE(std::string::npos, out.find("\"ok\":false")) << out;
    EXPECT_NE(std::string::npos, out.find("\"code\":\"UNKNOWN_CMD\"")) << out;
    host_destroy(h);
}

// 6b. reserved-namespace rejection: a user command whose top-level "qzjs" is numeric is rejected at entry (-1),
// never queued. Without this guard rt_main would treat it as a system-level CONTROL and consume it in place --
// the command silently disappears, with no receipt and no error, so the caller waits for a correl forever.
TEST(control_, reserved_qzjs_namespace_rejected) {
    HostCtx *h = host_create_ctl();
    ASSERT_NE(nullptr, h);
    EXPECT_EQ(-1, host_control(h, R"({"op":"eval","correl":"c6b","qzjs":1,"code":"1+1"})"));
    EXPECT_EQ(-1, host_control(h, R"({"op":"eval","correl":"c6c","qzjs":1})"));
    // rejection = not queued => no receipt to wait for; and it does not affect later normal commands (the same correl is fine too,
    // since ctl_unregister already cleaned up on the push-failure path).
    EXPECT_EQ(0, host_control(h, ctl_eval_json("c6d", "6*7")));
    std::string out;
    ASSERT_TRUE(host_wait_ctl(h, "c6d", &out)) << out;
    EXPECT_NE(std::string::npos, out.find("\"result\":42")) << out;
    host_destroy(h);
}

// 6c. a non-numeric qzjs key is not the reserved namespace and is still accepted as a user command (the criterion is "numeric",
// not "the key exists" -- otherwise a normal command carrying a string field would be wrongly rejected).
TEST(control_, non_numeric_qzjs_key_still_accepted) {
    HostCtx *h = host_create_ctl();
    ASSERT_NE(nullptr, h);
    std::string cmd = std::string(R"({"op":"eval","correl":"c6e","qzjs":"x","script":)") +
                      JSON_string("1+2") + "}";
    EXPECT_EQ(0, host_control(h, cmd));
    std::string out;
    ASSERT_TRUE(host_wait_ctl(h, "c6e", &out)) << out;
    EXPECT_NE(std::string::npos, out.find("\"result\":3")) << out;
    host_destroy(h);
}

// 6d. correl is required: receipts land in the mailbox asynchronously and correl is the only way to pair them. If accepted without correl,
// a correl="" receipt would be posted to the host mailbox -- unattributable to any command and impossible to discard, only
// waiting for timeout. So reject at entry (-1) instead of producing unpairable output.
TEST(control_, missing_correl_rejected) {
    HostCtx *h = host_create_ctl();
    ASSERT_NE(nullptr, h);
    EXPECT_EQ(-1, host_control(h, R"({"op":"metrics"})"));
    EXPECT_EQ(-1, host_control(h, R"({"op":"metrics","correl":""})"));
    EXPECT_EQ(-1, host_control(h, R"({"op":"metrics","correl":123})"));  // not a string
    // rejection must not leave residue such as "an extra correl="" receipt in the mailbox": later normal commands'
    // pairing and content must be unaffected.
    EXPECT_EQ(0, host_control(h, ctl_eval_json("c6f", "1+1")));
    std::string out;
    ASSERT_TRUE(host_wait_ctl(h, "c6f", &out)) << out;
    EXPECT_EQ(std::string::npos, out.find("\"correl\":\"\"")) << out;
    EXPECT_NE(std::string::npos, out.find("\"correl\":\"c6f\"")) << out;
    host_destroy(h);
}

// 6e. the **internal** return codes and the criterion order must also be pinned, otherwise "the two places must agree" is just a comment.
//
// The public qz_control normalizes any non-zero to -1 (that is the public contract, hosts comparing == -1 must not
// suddenly see -2/-3), so the difference between the two rejections is invisible publicly. The endpoint however must reply with different
// frames based on that difference, so it can only live internally -- and internally there were no assertions at all before, not a single
// grep hit in the whole repo. Earlier the two entries even checked in **opposite order**: the same bytes (no correl and a reserved key) were
// reported as "reserved namespace" at the sink and "missing correl" at the endpoint.
static const char kBothOffenses[] =
    R"({"op":"eval","qzjs":1,"script":"1+1"})";

TEST(control_, internal_codes_distinguish_rejections) {
    HostCtx *h = host_create_ctl();
    ASSERT_NE(nullptr, h);
    // internal sink: the two rejections must give **different** codes, the endpoint replies differently based on them.
    // Always use strlen for lengths, **never hand-written literals**: a wrong one is an out-of-bounds read, and ASAN reports
    // "global-buffer-overflow in __interceptor_memcpy" -- far from "length miscalculated". The first version here
    // wrote the 16-character {"op":"metrics"} as 20 and was caught immediately by ASAN. Same class as this round's fixed
    // qz_post_message length literal 26 (should be 29).
    static const char kNoCorrel[] = R"({"op":"metrics"})";
    static const char kReserved[] = R"({"op":"eval","correl":"z1","qzjs":1})";
    EXPECT_EQ(-2, qz_control_sink(h->rt, kNoCorrel, strlen(kNoCorrel), NULL));
    EXPECT_EQ(-3, qz_control_sink(h->rt, kReserved, strlen(kReserved), NULL));
    // public surface: both rejections are -1 (the public contract must not leak internal codes).
    EXPECT_EQ(-1, host_control(h, R"({"op":"metrics"})"));
    host_destroy(h);
}

TEST(control_, both_entries_agree_on_verdict_order) {
    HostCtx *h = host_create_ctl();
    ASSERT_NE(nullptr, h);
    const size_t n = strlen(kBothOffenses);
    // The endpoint entry requires control_plane == QZ_CONTROL_LOCAL up front, and this harness creates an
    // IN_PROC one; without changing it, it would return -1 before reaching the criteria, and what we compared would just be "wrong mode".
    // Here the function only needs to pass that gate (no real listen), so just change the field.
    h->rt->config.control_plane = QZ_CONTROL_LOCAL;
    // Same bytes, both entries must give the same code. Once the criteria are shared (ctl_check_accept) this
    // always holds; it is the regression lock for "order must be shared too" -- earlier the two entries differed in order and
    // these bytes got two different answers, -3 and -2.
    EXPECT_EQ(qz_control_sink(h->rt, kBothOffenses, n, NULL),
              qz_control_endpoint_cmd(h->rt, kBothOffenses, n, NULL, NULL));
    // the public surface likewise only gives -1.
    EXPECT_EQ(-1, host_control(h, kBothOffenses));
    host_destroy(h);
}

// 6f. interrupt without correl: **must produce no receipt**, not a single one.
//
// The entire reason the "correl required" guard exists: if accepted without correl, a correl="" receipt is posted to the host
// mailbox -- unattributable to any command and impossible to discard, only waiting for timeout.
//
// interrupt is the only command that does not rely on receipt pairing (its effect is an atomic flag, effective on delivery), so the guard
// exempts it. But **exemption is not a free pass to the end**: earlier I only moved the guard after the flag was set, so interrupt went
// on down to qz_ctl_register(rt, NULL, ...) (registering an empty strdup("") key entry) and got queued; in dispatch's interrupt
// branch ctl_claim(rt, NULL) starts with `if (!correl) return 1` (never looks at the table) and still produces a correl="" receipt.
// So while the guard was bypassed, exactly what it protects came back. The correct shape is "stop right after setting the flag":
// no registration, no queueing, no receipt.
//
// This assertion can only go through **public qz_control** (= the sink entry): the endpoint path goes through ctl_local_command,
// which was always correct, so item 4 of test/probe_ctl_reject_frames.c could not catch this regression (measured: with the
// fix removed the probe is all green). It must also drain via raw qz_recv_message -- the host_wait_ctl eval
// pairing shim discards correl="" orphans first. Negative control measured: with the fix removed this test reports orphan=true.
TEST(control_, interrupt_without_correl_emits_no_orphan_receipt) {
    HostCtx *h = host_create_ctl();
    ASSERT_NE(nullptr, h);

    static const char kInt[] = R"({"op":"interrupt"})";
    // must not be rejected (that would silently break the public API: interrupt is exactly what should not be held up by a missing correl).
    EXPECT_EQ(0, host_control(h, kInt));

    // Must inspect the mailbox with a **raw drain**, not host_wait_ctl: that shim carries eval-pairing semantics and
    // lets through only frames matching the waited correl, discarding correl="" orphans before they reach the assertion.
    // I fell into this trap -- the first version asserted on host_wait_ctl's result, and under the negative control (fix removed) it was green anyway.
    bool orphan = false;
    for (int round = 0; round < 4 && !orphan; round++) {
        char *json = nullptr;
        size_t len = 0;
        if (qz_recv_message(h->rt, &json, &len, round == 0 ? 600 : 200) != 0)
            continue;
        std::string f(json, len);
        qz_free_message(json);
        if (f.find("\"correl\":\"\"") != std::string::npos) orphan = true;
    }
    EXPECT_FALSE(orphan)
        << "interrupt without correl produced an orphan correl=\"\" receipt "
           "(unattributable to any command, impossible to discard, only waiting for timeout)";

    // Also confirm interrupt did not break the runtime: normal commands still get receipts.
    EXPECT_EQ(0, host_control(h, ctl_eval_json("k1", "1+1")));
    std::string out;
    ASSERT_TRUE(host_wait_ctl(h, "k1", &out)) << out;
    EXPECT_NE(std::string::npos, out.find("\"result\":2")) << out;
    host_destroy(h);
}

static int64_t now_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void nap_ms(int ms) {
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, nullptr);
}

// 6g. the single-consumer contract is a **load-bearing wall** and must have a runtime criterion.
//
// qz_out_pop's head is read/written **non-atomically**, and the comment says "consumer owns head, so no
// lock is needed" -- true under the single-consumer premise. With two threads popping concurrently: both read the same
// head, each frees the same node (double free), and each returns the same next
// -> one message delivered twice, another silently lost. The header comment has long spelled out this danger,
// yet nothing in the library stops anyone from violating it -- silent memory corruption.
//
// The criterion is deliberately per-call (acquire on entry, release on exit) rather than permanent ownership: the contract says "**at most
// one thread at a time**", and permanent ownership would flag "A drained, then hands over to B" as a violation too. So
// this locks both halves: concurrent use must be rejected, **sequential handoff must still work**.
TEST(control_, mailbox_single_consumer_is_enforced) {
    HostCtx *h = host_create_ctl();
    ASSERT_NE(nullptr, h);
    // Drain any frames produced during startup first, so the blocking call below really blocks.
    host_fill(h, 300);

    // Thread A holds the lock blocked (empty mailbox + long timeout).
    std::atomic<bool> a_in{false};
    std::thread a([&] {
        a_in.store(true, std::memory_order_release);
        char *j = nullptr;
        size_t l = 0;
        qz_recv_message(h->rt, &j, &l, 5000);   // blocks for 5s
        if (j) qz_free_message(j);
    });
    for (int i = 0; i < 200 && !a_in.load(std::memory_order_acquire); i++)
        nap_ms(10);

    // B calls while A is blocked: must get -1 rather than popping the queue concurrently.
    bool refused = false;
    for (int i = 0; i < 200 && !refused; i++) {
        char *j = nullptr;
        size_t l = 0;
        int r = qz_recv_message(h->rt, &j, &l, 0);
        if (j) qz_free_message(j);
        if (r < 0) refused = true;
        if (!refused) nap_ms(10);
    }
    EXPECT_TRUE(refused)
        << "second thread's qz_recv_message must be rejected while one is consuming (-1); "
           "allowing it means concurrently popping a lock-free MPSC queue -> double free";

    a.join();

    // Sequential handoff stays legal: after A exits, B must get a "normal result" (empty mailbox -> 1 timeout,
    // not -1). This locks the per-call choice rather than permanent ownership.
    {
        char *j = nullptr;
        size_t l = 0;
        int r = qz_recv_message(h->rt, &j, &l, 0);
        if (j) qz_free_message(j);
        EXPECT_GE(r, 0) << "A should have handed the consumption right back after exiting (sequential handoff must work): r=" << r;
    }
    host_destroy(h);
}

// 6h. the **effect** of interrupt (not just its receipt).
//
// Previously the only interrupt coverage was test_ctl_e2e.sh checking whether the receipt contains
// `"interrupted":true` -- but that receipt is produced **unconditionally** by the dispatch path, regardless of whether the engine was
// actually interrupted. In other words: if the interrupt handler were never installed, or the flag misread, or the JS side never
// checked it, all existing tests would still pass. Yet the substance of §3.9 "effective on delivery" is exactly the
// handler at the engine's instruction boundary cutting a long task short.
//
// The criterion uses a **control group**, otherwise "no done received" proves nothing (the script may have errored):
// - control group: no interrupt -> the busy-wait 3s script **must** finish and return done (proving the script itself can finish)
// - experiment group: send interrupt -> the same script must **not** show done within 1.5s (proving it was interrupted)
// Busy-wait rather than sleep: sleep yields voluntarily, and the flag is checked only at instruction boundaries, so it would not test that.
//
// interrupt goes through the **no-correl** path, since this round just changed it to "accept + no registration, no queueing",
// and it must still work -- exactly what is easiest to break with an "innocent correl guard".
static const char kBusyScript[] =
    "onmessage = function (e) {\n"
    "  var t = Date.now(), x = 0;\n"
    "  while (Date.now() - t < 3000) { x++; }\n"     /* busy-wait 3s, no yielding */
    "  postMessage('done:' + x);\n"
    "};\n";

/* Always strlen for lengths: hand-written literals have already bitten once (the 8-character {"go":1} written as 9 read one byte too many,
 * * made the JSON invalid and the message never processed, so the control group failed falsely). */
static void post_go(qz_t *rt) {
    static const char kGo[] = "{\"go\":1}";
    qz_post_message(rt, kGo, strlen(kGo));
}

/* Wait only, do not send. **Sending and waiting must be separate**: the first version merged them into one helper, but the experiment group needs to start waiting
 * * after sending and after the interrupt is delivered -- so it sent the message twice, and the second one ran the full 3s after the flag was
 * * consumed and produced done normally, so the test falsely reported "interrupt did not interrupt". */
static bool wait_done(qz_t *rt, int budget_ms) {
    int64_t deadline = now_ms() + budget_ms;
    for (;;) {
        int wait = (int)(deadline - now_ms());
        if (wait <= 0) break;
        char *json = nullptr;
        size_t len = 0;
        if (qz_recv_message(rt, &json, &len, wait) != 0) break;
        bool done = strstr(json, "done:") != nullptr;
        qz_free_message(json);
        if (done) return true;
    }
    return false;
}

// This was long DISABLED_ due to a **real defect**. The defect is fixed, so the test is promoted to a regular gate.
//
// [The defect] Interrupting a running script left a JS object behind in the runtime, and at destroy time it hit
//     quickjs.c: JS_FreeRuntime: Assertion `list_empty(&rt->gc_obj_list)' failed
// an assert and aborted in Debug; with NDEBUG the assert is compiled out and that batch of objects **silently leaks**
// (valgrind measured ~158KB per occurrence, and repeated create/destroy under the THREAD model inevitably accumulates).
// So it was not "only a test problem".
//
// [Root cause -- it is in this repo, not in vendored quickjs-ng]
// Interrupting necessarily throws an uncatchable InternalError. Five places in this repo, `qz_js_call_cleanup()` among them,
// wrote `JS_GetException(ctx);` -- **discarding the return value**. JS_GetException has **transfer** semantics
// (it hands ownership of current_exception to the caller and clears the slot), so discarding the return value discards
// ownership of one reference: that Error object's refcount never reaches 0, and through the
// error backtrace it keeps the whole interpreter frame graph alive, so `gc_obj_list` is never empty.
// The fix is to add `JS_FreeValue(ctx, JS_GetException(ctx));` (bridge.c x3, worker.c x2).
//
// [How the attribution was overturned, kept here so it is not repeated]
// The first judgement was that the engine had asymmetric reference transfer on the interrupt path, so
// deps/quickjs-ng-teardown-sweep.patch was added (force-clearing gc_obj_list at teardown). That patch
// did make the leak zero (valgrind 0 bytes), but it was **a fallback, not a cure**: it suppressed "live objects
// at destroy time" without explaining "why they were referenced". With it removed and only the 5-line fix above,
// Debug asserts pass + valgrind 0 bytes -- so the sweep patch was deleted entirely.
// Lesson: when a Debug assert fires, suspect "whose reference was not released" first, do not rush to change the engine.
//
// Minimal repro (independent of this gtest): create a runtime whose onmessage runs `while (Date.now()-t<3000){x++;}`
// -> postMessage -> after 150ms send `{"op":"interrupt"}` (without correl) ->
// wait for the mailbox to drain -> qz_destroy, and it asserts right there before the fix. Contrast: without interrupt the same script destroys cleanly.
TEST(control_, interrupt_actually_aborts_running_script) {
    /* The budget must be **greater** than the script's natural duration (3s busy-wait), otherwise "no done received" could mean it was interrupted
     * * or that it simply had not finished -- the first version set the experiment budget to 1500ms < 3000ms, so the negative control (interrupt handler
     * * removed) was green anyway. Same budget, two opposite conclusions, no knife-edge. */
    const int kBudget = 5000;
    // Control group: no interrupt, the script **must** finish within the same budget -- this also pins that the natural duration
    // is within the budget, so the experiment group's "done never appears" is meaningful.
    {
        HostCtx *h = host_create_ctl_with_script(kBusyScript);
        ASSERT_NE(nullptr, h);
        post_go(h->rt);
        EXPECT_TRUE(wait_done(h->rt, kBudget))
            << "control group: the 3s busy-wait script did not finish within the same budget -- the experiment group's criterion is meaningless "
               "(either the script is broken or the budget is too small)";
        host_destroy(h);
    }
    // Experiment group: send interrupt (without correl), done **never** appears within the same budget
    {
        HostCtx *h = host_create_ctl_with_script(kBusyScript);
        ASSERT_NE(nullptr, h);
        post_go(h->rt);
        nap_ms(150);                      /* let the JS thread really enter the loop */
        static const char kInt[] = R"({"op":"interrupt"})";
        EXPECT_EQ(0, host_control(h, kInt)) << "interrupt without correl must not be rejected";
        EXPECT_FALSE(wait_done(h->rt, kBudget))
            << "interrupt did not interrupt the busy-wait script: the interrupt handler at the engine's instruction boundary had no effect "
               "(the receipt is still sent anyway, so checking only the receipt cannot detect this; and the budget already exceeds the script's "
               "natural duration, so \"done never appeared\" can only mean it was interrupted)";
        /* after interrupting, the runtime must still be usable: interrupt pauses, it does not break */
        EXPECT_EQ(0, host_control(h, ctl_eval_json("k2", "6*7")))
            << "the runtime is unusable after interrupt";
        std::string out;
        if (host_wait_ctl(h, "k2", &out))
            EXPECT_NE(std::string::npos, out.find("\"result\":42")) << out;
        else
            ADD_FAILURE() << "no receipt for a normal command after interrupt: " << out;
        host_destroy(h);
    }
}

// The **destroy-time leak** after an interrupt is invisible to any assertion in Release (NDEBUG compiles out
// the gc_obj_list assert), so there must be a criterion that also runs with NDEBUG.
//
// The criterion uses process RSS rather than metrics' heap_bytes: the leak happens **after** qz_destroy,
// when the JSRuntime no longer exists, and heap_bytes (JS_ComputeMemoryUsage hangs off rt)
// cannot measure it. Measured: heap_bytes is identical with and without the fix (5329 bytes, exactly) --
// the metric measures "who holds how much while rt is alive", not "how much leaked after destroy".
//
// Criterion shape: repeatedly create -> interrupt -> destroy in one process, and watch whether RSS accumulates monotonically.
// This is exactly the real THREAD-model scenario (repeated start/stop in one process) and the target shape of this fix.
// Measured leak ~160 KB per cycle and fully linear (without the fix: cycle1 7576 -> cycle7 8552 KB),
// constant 6452 KB with zero growth over 8 cycles after the fix. The threshold is 128 KB: well below one cycle's 160 KB,
// while absorbing allocator jitter.
#ifdef NDEBUG
static long rss_kb() {
    FILE *f = fopen("/proc/self/statm", "r");
    if (!f) return -1;
    long total = 0, resident = 0;
    if (fscanf(f, "%ld %ld", &total, &resident) != 2) { fclose(f); return -1; }
    fclose(f);
    return resident * (sysconf(_SC_PAGESIZE) / 1024);
}
#endif

// Skipped in Debug builds: there the gc_obj_list assert aborts directly (far more sensitive than RSS, and
// without allocator jitter). Measured: RSS grows ~6.5 MB per cycle in Debug but zero in Release --
// Debug's arena/page retention policy is entirely different from Release, and the same threshold means opposite things on the two
// sides, so reusing it across builds would only make this gate permanently red on Debug and pointless.
// This one is only to fill the Release blind spot: with NDEBUG the assert is compiled out and that batch of leftover objects leaked silently.
#ifdef NDEBUG
TEST(control_, interrupt_then_destroy_does_not_accumulate_across_cycles) {
    // prerequisite for reading RSS. Platforms without /proc/self/statm (e.g. macOS) skip rather than fail falsely --
    // this criterion relies on Linux's process memory view and has no equivalent elsewhere.
    if (rss_kb() < 0) {
        GTEST_SKIP() << "/proc/self/statm unavailable, this criterion only covers Linux";
    }

    const int kCycles = 8;
    /* Measured one-time allocator/arena step: 136-140 KB (samples below), flat afterwards;
     * a real leak adds ~160 KB every cycle. 192 KB absorbs the step and is crossed by a
     * leak within two cycles, so the four-cycle window still catches it. */
    const long kBudgetKb = 192;
    long samples[kCycles];

    for (int i = 0; i < kCycles; i++) {
        HostCtx *h = host_create_ctl_with_script(kBusyScript);
        ASSERT_NE(nullptr, h) << "failed to create the runtime in cycle " << i;
        post_go(h->rt);
        nap_ms(150);                        /* let the JS thread really enter the busy-wait */
        EXPECT_EQ(0, host_control(h, R"({"op":"interrupt"})"));
        nap_ms(120);
        host_destroy(h);                    /* the leak happens after this */
        samples[i] = rss_kb();
    }
    // One-shot warmup (arena pools, allocator state shared with the rest of the test binary) can
    // step RSS by roughly one leak's worth; a real leak keeps growing. Compare four cycles apart:
    // a leak adds ~640 KB there, while any single warmup step is absorbed.
    long delta = samples[kCycles - 1] - samples[3];
    EXPECT_LE(delta, kBudgetKb)
        << "RSS grew " << delta << " KB between cycle 3 and cycle 7 (budget " << kBudgetKb
        << " KB) -- accumulating leak at destroy time. Without the fix it grows ~160 KB per cycle, "
           "linearly. Samples: " << samples[0] << " " << samples[1] << " " << samples[2] << " "
        << samples[3] << " " << samples[4] << " " << samples[5] << " " << samples[6] << " " << samples[7] << " KB";
}
#else
TEST(control_, interrupt_then_destroy_does_not_accumulate_across_cycles) {
    GTEST_SKIP() << "Debug builds are covered by the gc_obj_list assert, the RSS criterion is Release-only";
}
#endif

// 7. timeout: blocking the JS thread makes later control commands expire -> code:TIMEOUT
// First send a plain eval (post_message) blocking the JS thread ~50-200ms (not host_eval, to avoid
// waiting for the response); then immediately send a control command with timeout_ms=1. msgq is FIFO, so the control command queues
// behind the blocking eval; while eval runs, the control entry expires, and at dispatch ctl_claim
// finds deadline < now -> invalidated + TIMEOUT receipt.
TEST(control_, timeout) {
    HostCtx *h = host_create_ctl();
    ASSERT_NE(nullptr, h);
    int id = ++h->eval_id;
    std::string block = "{\"cmd\":\"eval\",\"id\":" + std::to_string(id) +
                        ",\"code\":" + JSON_string("var i=0;while(i<5000000)i++;1") + "}";
    ASSERT_EQ(0, qz_post_message(h->rt, block.data(), block.size()));
    EXPECT_EQ(0, host_control(h, R"({"op":"metrics","correl":"c7","timeout_ms":1})"));
    std::string out;
    ASSERT_TRUE(host_wait_ctl(h, "c7", &out, 10000)) << out;
    EXPECT_NE(std::string::npos, out.find("\"code\":\"TIMEOUT\"")) << out;
    host_destroy(h);
}

// 8. gc op: build a reference cycle (no external refs -> only mark-sweep can reclaim it) -> the "gc" receipt reports the reclaimed amount,
// heap falls back. Guards the core behavior "the explicit drive point of deterministic GC really reclaims cycles":
// with implicit threshold GC off by default (JS_SetGCThreshold((size_t)-1)), if "gc" were not wired to
// JS_RunGC, heap would not fall here -> the cycle leaks forever.
TEST(control_, gc_reclaims_cycle_heap) {
    HostCtx *h = host_create_ctl();
    ASSERT_NE(nullptr, h);

    auto heap_of = [&](const char *correl) -> long long {
        EXPECT_EQ(0, host_control(h, std::string("{\"op\":\"metrics\",\"correl\":\"") +
                                      correl + "\"}"));
        std::string out;
        EXPECT_TRUE(host_wait_ctl(h, correl, &out)) << out;
        size_t p = out.find("\"heap_bytes\":");
        if (p == std::string::npos) return -1;
        return atoll(out.c_str() + p + 13);
    };

    long long base = heap_of("g-base");
    ASSERT_GT(base, 0);

    // 3000 self-referencing cycles: each ~ Array(256), no external refs once they leave scope.
    ASSERT_EQ(0, host_control(h, ctl_eval_json(
        "g-mk", "for(let i=0;i<3000;i++){const o={buf:new Array(256).fill(1)};o.self=o;};1")));
    std::string out;
    ASSERT_TRUE(host_wait_ctl(h, "g-mk", &out)) << out;

    long long after_alloc = heap_of("g-alloc");
    EXPECT_GT(after_alloc, base + (1 << 20)) << "cycles should raise the heap significantly; a too-small measured difference = the script did not create cycles";

    ASSERT_EQ(0, host_control(h, R"({"op":"gc","correl":"g-run"})"));
    ASSERT_TRUE(host_wait_ctl(h, "g-run", &out)) << out;
    EXPECT_NE(std::string::npos, out.find("\"ok\":true")) << out;
    size_t rp = out.find("\"reclaimed_bytes\":");
    ASSERT_NE(std::string::npos, rp) << out;
    long long reclaimed = atoll(out.c_str() + rp + 18);
    EXPECT_GT(reclaimed, (1 << 20)) << out;

    long long after_gc = heap_of("g-after");
    // back to baseline order (2MB slack absorbs engine-internal caches/fragmentation).
    EXPECT_LT(after_gc, base + (2 << 20)) << "gc should drop the heap back near baseline; not dropping = the cycles were not reclaimed";
    host_destroy(h);
}

/* GC counters (constraints 3 5): gc_runs counts only **explicit** drive points (qz_gc_drive is the only entry),
 * * so "drive N times -> N" is a cross-process confirmation channel (host drive vs actual RT execution), **not** a
 * * detector of implicit GC -- the engine's own GC does not pass through here. Pause duration is a wall-clock diagnostic,
 * * asserted only for internal consistency (total == last after one, total >= last after two), never an absolute value
 * * (machine-dependent, impossible to reproduce bit for bit anyway). */
TEST(control_, gc_counters_track_explicit_drives) {
    HostCtx *h = host_create_ctl();
    ASSERT_NE(nullptr, h);

    /* read an integer counter from a metrics receipt (same source rt->gc_*, no side effects). */
    auto metric = [&](const char *correl, const char *key) -> long long {
        EXPECT_EQ(0, host_control(h, std::string("{\"op\":\"metrics\",\"correl\":\"") +
                                      correl + "\"}"));
        std::string out;
        EXPECT_TRUE(host_wait_ctl(h, correl, &out)) << out;
        std::string k = std::string("\"") + key + "\":";
        size_t p = out.find(k);
        if (p == std::string::npos) return -1;
        return atoll(out.c_str() + p + k.size());
    };
    /* receipt of the control-plane gc op (it **really** runs a collection and accounts for it). */
    auto gc_op = [&](const char *correl, const char *key) -> long long {
        EXPECT_EQ(0, host_control(h, std::string("{\"op\":\"gc\",\"correl\":\"") + correl + "\"}"));
        std::string out;
        EXPECT_TRUE(host_wait_ctl(h, correl, &out)) << out;
        std::string k = std::string("\"") + key + "\":";
        size_t p = out.find(k);
        if (p == std::string::npos) return -1;
        return atoll(out.c_str() + p + k.size());
    };

    EXPECT_EQ(0, metric("c0", "gc_runs")) << "a freshly created runtime should have no explicit GC";

    /* create cycles to raise the heap (same as gc_reclaims_cycle_heap) but without driving collection. This asserts
     * * "no accounting": gc_runs counts only the drives we did ourselves, and the heap growing does not move it.
     * * (**Not** evidence that "the engine did not GC secretly" -- implicit GC never goes through qz_gc_drive,
     * * the counter cannot see it. Detecting that would need an engine hook.) */
    std::string out;
    ASSERT_EQ(0, host_control(h, ctl_eval_json(
        "c-mk", "for(let i=0;i<3000;i++){const o={buf:new Array(256).fill(1)};o.self=o;};1")));
    ASSERT_TRUE(host_wait_ctl(h, "c-mk", &out)) << out;
    EXPECT_EQ(0, metric("c1", "gc_runs")) << "no count without a drive";

    long long runs1 = gc_op("c-gc1", "gc_runs");
    EXPECT_EQ(1, runs1) << "one gc op run should count 1";
    long long last1 = metric("c2", "gc_last_us");
    long long total1 = metric("c3", "gc_total_us");
    EXPECT_GE(last1, 0);
    EXPECT_EQ(last1, total1) << "ran only once -> total == last";

    EXPECT_EQ(2, gc_op("c-gc2", "gc_runs"));
    EXPECT_EQ(2, metric("c4", "gc_runs")) << "metrics and gc receipts must share the same source";
    EXPECT_GE(metric("c5", "gc_total_us"), metric("c6", "gc_last_us"))
        << "after two runs the total should be >= the last";

    /* qz_gc() (the public C API) goes through a **different** drive path: msgq GC_RUN -> wake
     * * safety point -> qz_gc_drive. It shares the same inbound FIFO as control commands, so the
     * * metrics command after it is necessarily processed after it. All three call sites must account, a missed one makes the count too small. */
    ASSERT_EQ(0, qz_gc(h->rt));
    EXPECT_EQ(3, metric("c7", "gc_runs")) << "qz_gc() should count too (another drive path)";

    host_destroy(h);
}

/* ---- op:"context": host-addressable per-document realm ----
 *
 * * Background in brain document-global-environment: browser semantics are "one document = one
 * * brand-new global environment". qzjs's existing model is "the host only sees the main context", and sub-contexts can only be created
 * * by JS-side qzContext.spawn, with active switching back to main afterwards, so the host cannot keep pointing eval at them.
 * * op:"context" fills exactly that gap. */

// Extract id from the receipt (good enough: the receipt is `{"ctl":true,...,"id":N}`).
static int receipt_id(const std::string &r) {
    size_t p = r.find("\"id\":");
    if (p == std::string::npos) return -1;
    return atoi(r.c_str() + p + 5);
}

static std::string ctx_eval_cmd(const char *correl, int ctx_id, const char *script) {
    return std::string("{\"op\":\"eval\",\"correl\":\"") + correl +
           "\",\"ctx_id\":" + std::to_string(ctx_id) + ",\"script\":" +
           JSON_string(script) + "}";
}

TEST(control_, context_new_is_addressable_and_isolated) {
    HostCtx *h = host_create_ctl();
    ASSERT_NE(nullptr, h);
    std::string out;

    ASSERT_EQ(0, host_control(h, R"({"op":"context","correl":"cn1","action":"new"})"));
    ASSERT_TRUE(host_wait_ctl(h, "cn1", &out)) << out;
    ASSERT_NE(std::string::npos, out.find("\"ok\":true")) << out;
    int id = receipt_id(out);
    ASSERT_GE(id, 1) << out;   // the main context occupies 0

    /* new does **not change active**: the host still "sees only main", commands without ctx_id keep landing in main. */
    ASSERT_EQ(0, host_control(h, R"({"op":"context","correl":"ca1","action":"active"})"));
    ASSERT_TRUE(host_wait_ctl(h, "ca1", &out)) << out;
    EXPECT_EQ(0, receipt_id(out)) << out;

    /* the sub-realm's globals do not leak into main. */
    ASSERT_EQ(0, host_control(h, ctx_eval_cmd("ce1", id,
        "globalThis.__only_child = 7; 1")));
    ASSERT_TRUE(host_wait_ctl(h, "ce1", &out)) << out;
    ASSERT_NE(std::string::npos, out.find("\"ok\":true")) << out;

    ASSERT_TRUE(host_value(h, "typeof globalThis.__only_child", &out));
    EXPECT_EQ("undefined", out) << out;

    /* with ctx_id you see the sub-realm's own globals. */
    ASSERT_EQ(0, host_control(h, ctx_eval_cmd("ce2", id,
        "String(globalThis.__only_child)")));
    ASSERT_TRUE(host_wait_ctl(h, "ce2", &out)) << out;
    EXPECT_NE(std::string::npos, out.find("\"result\":\"7\"")) << out;

    /* after destroy the id is no longer addressable; the main context is always usable. */
    std::string dcmd = "{\"op\":\"context\",\"correl\":\"cd1\",\"action\":\"destroy\",\"id\":" +
                       std::to_string(id) + "}";
    ASSERT_EQ(0, host_control(h, dcmd));
    ASSERT_TRUE(host_wait_ctl(h, "cd1", &out)) << out;
    EXPECT_NE(std::string::npos, out.find("\"ok\":true")) << out;

    ASSERT_EQ(0, host_control(h, ctx_eval_cmd("ce3", id, "1")));
    ASSERT_TRUE(host_wait_ctl(h, "ce3", &out)) << out;
    EXPECT_NE(std::string::npos, out.find("\"code\":\"NOT_FOUND\"")) << out;

    ASSERT_TRUE(host_value(h, "1+1", &out));
    EXPECT_EQ("2", out) << out;
    host_destroy(h);
}

/* per_context_bytecode: whether the host's initial_bytecode also runs in **non-main** contexts.
 * * The two tests contrast each other -- running only the "yes" one cannot prove the switch discriminates. */
static HostCtx *host_create_ctl_bc(const uint8_t *bc, size_t bc_len,
                                   int per_context) {
    auto *h = new HostCtx();
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = kTestBootstrap;
    cfg.control_plane = QZ_CONTROL_IN_PROC;
    cfg.initial_bytecode = bc;
    cfg.initial_bytecode_len = bc_len;
    cfg.per_context_bytecode = per_context;
    h->rt = qz_create(&cfg);
    if (!h->rt) { delete h; return nullptr; }
    return h;
}

static std::string child_marker(HostCtx *h, const char *correl) {
    std::string out;
    if (host_control(h, R"({"op":"context","correl":"pn1","action":"new"})") != 0)
        return "<ctl-failed>";
    if (!host_wait_ctl(h, "pn1", &out)) return "<no-receipt>";
    int id = receipt_id(out);
    if (id < 0) return "<no-id>";
    if (host_control(h, ctx_eval_cmd(correl, id,
            "String(globalThis.__doc_boot)")) != 0)
        return "<ctl-failed>";
    if (!host_wait_ctl(h, correl, &out)) return "<no-receipt>";
    size_t p = out.find("\"result\":");
    if (p == std::string::npos) return "<no-result>";
    return out.substr(p);
}

TEST(control_, per_context_bytecode_runs_in_new_context) {
    const char *src = "globalThis.__doc_boot = 'yes';";
    uint8_t *bc = nullptr; size_t bc_len = 0; char *err = nullptr;
    ASSERT_EQ(0, qz_compile(src, strlen(src), "<doc-boot>", &bc, &bc_len, &err))
        << (err ? err : "");
    ASSERT_NE(nullptr, bc);

    HostCtx *h = host_create_ctl_bc(bc, bc_len, 1);
    ASSERT_NE(nullptr, h);
    EXPECT_NE(std::string::npos, child_marker(h, "pe1").find("\"result\":\"yes\""));
    host_destroy(h);
    free(bc);
}

TEST(control_, per_context_bytecode_off_by_default) {
    const char *src = "globalThis.__doc_boot = 'yes';";
    uint8_t *bc = nullptr; size_t bc_len = 0; char *err = nullptr;
    ASSERT_EQ(0, qz_compile(src, strlen(src), "<doc-boot>", &bc, &bc_len, &err))
        << (err ? err : "");
    ASSERT_NE(nullptr, bc);

    HostCtx *h = host_create_ctl_bc(bc, bc_len, 0);
    ASSERT_NE(nullptr, h);
    EXPECT_NE(std::string::npos,
              child_marker(h, "po1").find("\"result\":\"undefined\""));
    host_destroy(h);
    free(bc);
}
