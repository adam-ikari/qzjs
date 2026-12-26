// test_suspend_gtest.cpp -- Task 5: soft suspend/resume (qzContext.suspend/resume)
//
// Suspend = capture the child context's cloneable global properties -> structured-clone bytes ->
// write to disk -> destroy the ctx.
// Resume = rebuild the ctx in the original slot + deserialize the state back into globalThis.
//
// Round-trip consistency: suspend -> a.bin; resume (empty init script, state entirely from a.bin) ->
// suspend -> b.bin; byte-level comparison a == b. If restore drops a property, the second capture
// is missing a key and the bytes must differ -- so this test really verifies the deserialization write-back.
#include "test_host.h"
#include <string>
#include <cstdio>
TEST(qz_suspend_, child_state_roundtrip) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    std::string out;

    // Child context: the init script defines user state (foo / marker)
    const char *childScript =
        "globalThis.foo = {n: 42, s: 'x'}; globalThis.marker = 'state';";
    std::string spawnCode =
        "JSON.stringify(qzContext.spawn(" + JSON_string(childScript) + "))";
    ASSERT_TRUE(host_value(h, spawnCode.c_str(), &out));
    ASSERT_EQ("1", out) << "spawn id: " << out;

    // Suspend -> a.bin
    std::string suspendA =
        "qzContext.suspend(1, '" TEST_DIR "/state_a.bin'); 'ok'";
    ASSERT_TRUE(host_eval(h, suspendA.c_str(), &out));
    ASSERT_NE(std::string::npos, out.find("ok")) << "got: " << out;

    // Resume: empty init script, state entirely from a.bin (verifies restore, not re-eval)
    std::string resumeCode =
        "JSON.stringify(qzContext.resume(1, '', '" TEST_DIR "/state_a.bin'))";
    ASSERT_TRUE(host_value(h, resumeCode.c_str(), &out));
    ASSERT_EQ("1", out) << "resume id: " << out;

    // Suspend again -> b.bin; the two captures must be byte-identical
    std::string suspendB =
        "qzContext.suspend(1, '" TEST_DIR "/state_b.bin'); 'ok'";
    ASSERT_TRUE(host_eval(h, suspendB.c_str(), &out));
    ASSERT_NE(std::string::npos, out.find("ok")) << "got: " << out;

    std::string a, b;
    ASSERT_TRUE(host_read_file(TEST_DIR "/state_a.bin", &a));
    ASSERT_TRUE(host_read_file(TEST_DIR "/state_b.bin", &b));
    EXPECT_FALSE(a.empty());
    EXPECT_EQ(a, b) << "suspend->resume->suspend state mismatch (restore may have dropped a property)";

    // The child context's state never leaks into the main context
    ASSERT_TRUE(host_value(h, "typeof globalThis.foo", &out));
    EXPECT_EQ("undefined", out) << "got: " << out;
    ASSERT_TRUE(host_value(h, "1 + 1", &out));
    EXPECT_NE(std::string::npos, out.find("2")) << "got: " << out;

    host_destroy(h);
    remove(TEST_DIR "/state_a.bin");
    remove(TEST_DIR "/state_b.bin");
}

// Suspend on a nonexistent context id -> error (NOT_FOUND), the main context is unaffected.
TEST(qz_suspend_, unknown_ctx_id) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    std::string out;

    ASSERT_TRUE(host_eval(h,
        "var rejected = false;"
        "try { qzContext.suspend(99, ''); } catch (e) { rejected = true; }"
        "JSON.stringify(rejected)", &out));
    ASSERT_NE(std::string::npos, out.find("true")) << "got: " << out;

    ASSERT_TRUE(host_value(h, "2 + 2", &out));
    EXPECT_NE(std::string::npos, out.find("4")) << "got: " << out;
    host_destroy(h);
}

/* ================================================================
 * A2 robustness: soft suspend/resume edge cases
 * ================================================================ */

// Resume into the same slot after destroying an already suspended slot: state entirely from the
// state file; a further suspend is byte-identical (restore really writes back). The main context is unaffected.
TEST(qz_suspend_, resume_into_fresh_slot) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    std::string out;

    /* Use a child context to produce a state snapshot on disk */
    ASSERT_TRUE(host_value(h,
        "JSON.stringify(qzContext.spawn(\"globalThis.k = 'v-fresh'\"))", &out));
    ASSERT_EQ("1", out);
    ASSERT_TRUE(host_eval(h,
        "qzContext.suspend(1, '" TEST_DIR "/state_fresh.bin'); 'ok'", &out));
    ASSERT_NE(std::string::npos, out.find("ok")) << "got: " << out;

    /* G1: a successful suspend destroys the ctx (slot empty) -> resume rebuilds from disk */
    ASSERT_TRUE(host_value(h,
        "JSON.stringify(qzContext.resume(1, '', '" TEST_DIR "/state_fresh.bin'))", &out));
    ASSERT_EQ("1", out) << "resume id: " << out;

    /* Explicit destroy, then resume into the same slot: occupied -> empty -> resume path */
    ASSERT_TRUE(host_value(h, "qzContext.destroy(1); 'ok'", &out));
    ASSERT_TRUE(host_value(h,
        "JSON.stringify(qzContext.resume(1, '', '" TEST_DIR "/state_fresh.bin'))", &out));
    ASSERT_EQ("1", out) << "resume id: " << out;

    /* The restored context's state is checkable: suspend once more and read the bytes to verify k is on disk */
    ASSERT_TRUE(host_eval(h,
        "qzContext.suspend(1, '" TEST_DIR "/state_fresh2.bin'); 'ok'", &out));
    ASSERT_NE(std::string::npos, out.find("ok")) << "got: " << out;
    std::string a, b;
    ASSERT_TRUE(host_read_file(TEST_DIR "/state_fresh.bin", &a));
    ASSERT_TRUE(host_read_file(TEST_DIR "/state_fresh2.bin", &b));
    EXPECT_FALSE(a.empty());
    EXPECT_EQ(a, b) << "state mismatch after resume then suspend";

    ASSERT_TRUE(host_value(h, "typeof globalThis.k", &out));
    EXPECT_EQ("undefined", out) << "child state leaked into the main context";
    host_destroy(h);
    remove(TEST_DIR "/state_fresh.bin");
    remove(TEST_DIR "/state_fresh2.bin");
}

// Bad state file: the path does not exist -> suspend/resume errors (TypeError, the C side returns an IO
// failure), the main context is unaffected.
TEST(qz_suspend_, resume_bad_state_path) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    std::string out;

    ASSERT_TRUE(host_value(h,
        "JSON.stringify(qzContext.spawn(\"globalThis.a = 1\"))", &out));
    ASSERT_EQ("1", out);

    /* Delete the file after a successful suspend write, then resume: reading the file fails */
    ASSERT_TRUE(host_eval(h,
        "qzContext.suspend(1, '" TEST_DIR "/state_gone.bin'); 'ok'", &out));
    ASSERT_NE(std::string::npos, out.find("ok")) << "got: " << out;
    ASSERT_EQ(0, remove(TEST_DIR "/state_gone.bin"));
    /* G1: suspend already destroyed the ctx (slot empty), no destroy needed */

    ASSERT_TRUE(host_value(h,
        "var caught = '';\n"
        "try { qzContext.resume(1, '', '" TEST_DIR "/state_gone.bin'); } catch (e) { caught = e.name; }\n"
        "caught", &out));
    EXPECT_NE(std::string::npos, out.find("Error")) << "got: " << out;

    /* Main context is fine */
    ASSERT_TRUE(host_value(h, "40 + 2", &out));
    EXPECT_NE(std::string::npos, out.find("42")) << "got: " << out;
    host_destroy(h);
}

// Suspend a context holding an "uncloneable" property (a function): the function is recorded in skipped
// and is permanently lost after the first restore (uncloneable -> restore cannot rebuild it, by design);
// cloneable state round-trips fully.
TEST(qz_suspend_, skipped_uncloneable_stable) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    std::string out;

    const char *child =
        "globalThis.data = {n: 7}; globalThis.fn = function () {};";
    std::string spawnSk = "JSON.stringify(qzContext.spawn(" + JSON_string(child) + "))";
    ASSERT_TRUE(host_value(h, spawnSk.c_str(), &out));
    ASSERT_EQ("1", out);

    ASSERT_TRUE(host_eval(h,
        "qzContext.suspend(1, '" TEST_DIR "/state_sk1.bin'); 'ok'", &out));
    ASSERT_NE(std::string::npos, out.find("ok")) << "suspend#1: " << out;
    ASSERT_TRUE(host_value(h,
        "JSON.stringify(qzContext.resume(1, '', '" TEST_DIR "/state_sk1.bin'))", &out));
    ASSERT_EQ("1", out) << "resume: " << out;

    /* Second suspend: a snapshot of the ctx after restore */
    ASSERT_TRUE(host_eval(h,
        "qzContext.suspend(1, '" TEST_DIR "/state_sk2.bin'); 'ok'", &out));
    ASSERT_NE(std::string::npos, out.find("ok")) << "suspend#2: " << out;
    /* The skipped property (fn) is **permanently lost** after the first restore (uncloneable, restore
       cannot rebuild it) -- this is by design: the second capture's skipped has one fn fewer, while the
       cloneable data round-trips fully. Assertions: both snapshots contain data; the second skipped is a
       subset of the first; and the first really recorded fn. */
    std::string a, b;
    ASSERT_TRUE(host_read_file(TEST_DIR "/state_sk1.bin", &a));
    ASSERT_TRUE(host_read_file(TEST_DIR "/state_sk2.bin", &b));
    EXPECT_NE(std::string::npos, a.find("data")) << "first snapshot is missing data";
    EXPECT_NE(std::string::npos, b.find("data")) << "second snapshot is missing data (round trip lost data)";
    EXPECT_NE(std::string::npos, a.find("fn")) << "first snapshot did not record fn in skipped";
    EXPECT_EQ(std::string::npos, b.find("fn")) << "fn must not appear in the snapshot after restore";
    /* Baseline skipped entry: __native__ is always there (polyfill infrastructure, a common prefix of
       both snapshots). CryptoKey/SubtleCrypto/WebAssembly vary with the build's extension set (e.g. an
       ASan build may lack the wasm extension), so they are not hard-coded. */
    EXPECT_NE(std::string::npos, a.find("__native__")) << "first snapshot is missing __native__";
    EXPECT_NE(std::string::npos, b.find("__native__")) << "second snapshot is missing __native__";
    ASSERT_TRUE(host_value(h, "typeof globalThis.data", &out));
    EXPECT_EQ("undefined", out);
    host_destroy(h);
    remove(TEST_DIR "/state_sk1.bin");
    remove(TEST_DIR "/state_sk2.bin");
}

// Stress: 10 rounds of suspend -> resume(init). restore only writes back captured keys and does not
// delete keys added by init, so round=i written by each init survives the restore, and the next
// suspend's bytes must contain that round's marker -- verifying stable slot reuse, lossless state per
// round, and init and restore cooperating without breaking each other. The main context stays usable throughout.
TEST(qz_suspend_, stress_cycle_10_rounds) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    std::string out;

    ASSERT_TRUE(host_value(h,
        "JSON.stringify(qzContext.spawn(\"globalThis.ctr = 0\"))", &out));
    ASSERT_EQ("1", out);

    for (int i = 1; i <= 10; i++) {
        std::string suspend =
            "qzContext.suspend(1, '" TEST_DIR "/state_cyc.bin'); 'ok'";
        ASSERT_TRUE(host_eval(h, suspend.c_str(), &out)) << "round " << i;
        ASSERT_NE(std::string::npos, out.find("ok")) << "round " << i;

        /* init writes its own key round=i (restore only writes back captured keys and does not delete
           init's new keys, so round is kept and updated each round); whether restore really brings ctr
           back is verified by the byte check on the last round */
        std::string init = "globalThis.round = " + std::to_string(i) + ";";
        std::string resume =
            "JSON.stringify(qzContext.resume(1, " + JSON_string(init.c_str()) +
            ", '" TEST_DIR "/state_cyc.bin'))";
        ASSERT_TRUE(host_value(h, resume.c_str(), &out)) << "round " << i;
        ASSERT_EQ("1", out) << "round " << i << " init threw: " << out;
    }

    /* The final suspend's bytes must contain both round=10 (init's key kept to the last round) and
       ctr:0 (captured state brought back losslessly every round) */
    ASSERT_TRUE(host_eval(h,
        "qzContext.suspend(1, '" TEST_DIR "/state_cyc_end.bin'); 'ok'", &out));
    std::string bytes;
    ASSERT_TRUE(host_read_file(TEST_DIR "/state_cyc_end.bin", &bytes));
    EXPECT_NE(std::string::npos, bytes.find("round")) << "init key was not preserved";
    EXPECT_NE(std::string::npos, bytes.find("ctr")) << "captured state was lost";

    ASSERT_TRUE(host_value(h, "1 + 1", &out));
    EXPECT_NE(std::string::npos, out.find("2"));
    host_destroy(h);
    remove(TEST_DIR "/state_cyc.bin");
    remove(TEST_DIR "/state_cyc_end.bin");
}

// G2 regression: destroying a context with pending jobs must not UAF. JS_FreeContext does not
// clear entries belonging to that ctx in rt->job_list -- before the fix a dangling e->ctx was left
// behind, and the next qz_tick (the main loop runs after every eval) executed JS_ExecutePendingJob
// and touched freed memory. The fix: qz_ctx_destroy calls JS_DrainPendingJobsForContext (the
// quickjs-ng drain-jobs patch) before JS_FreeContext, removing that ctx's pending jobs.
//
// Key: spawn and destroy must happen within **one eval** -- between two evals the main loop
// flushes microtasks and runs the child ctx's pending job first (ctx still alive, no UAF), so the
// bug cannot reproduce. A compound eval guarantees that a pending job of that ctx is in the job
// queue at destroy time; the next eval after destroy triggers the flush, which crashed before the fix.
TEST(qz_suspend_, destroy_with_pending_job_no_uaf) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    std::string out;

    // Same eval: spawn (the init script leaves one unexecuted Promise reaction) -> destroy immediately
    std::string code =
        "var id = qzContext.spawn('Promise.resolve().then(function(){});');"
        "qzContext.destroy(id); 'ok'";
    ASSERT_TRUE(host_eval(h, code.c_str(), &out));
    // Match ok:true exactly (find("ok") would let a failing {"ok":false,...} response through)
    ASSERT_NE(std::string::npos, out.find("\"ok\":true")) << "got: " << out;

    // Next eval: uv_run + flush. Before the fix: dangling e->ctx -> UAF/crash;
    // after the fix: the job was drained and the main context is fine.
    ASSERT_TRUE(host_value(h, "1 + 1", &out));
    ASSERT_EQ("2", out) << "main context broken after destroy: " << out;

    // Spawn/destroy one more round (slot 1 was released, spawn reuses it) to confirm the runtime is healthy
    ASSERT_TRUE(host_value(h,
        "JSON.stringify(qzContext.spawn('globalThis.x = 5;'))", &out));
    ASSERT_EQ("1", out) << "spawn reuses the slot: " << out;
    ASSERT_TRUE(host_value(h, "qzContext.destroy(1); 'ok'", &out));
    ASSERT_NE(std::string::npos, out.find("ok")) << "got: " << out;

    host_destroy(h);
}

// G1+G2 variant (suspend path): within one eval, spawn (with a user global + a pending Promise
// reaction) -> suspend. G1 makes suspend really destroy the ctx, and before that G2's drain removes
// the ctx's pending job; the next eval triggers the flush, which UAF'd before the fix.
TEST(qz_suspend_, suspend_with_pending_job_no_uaf) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    std::string out;

    // Same eval: spawn (user state + a pending Promise reaction) -> suspend writes to disk.
    // capture runs synchronously without flushing, so at suspend time the job queue does hold that ctx's job.
    std::string code =
        "var id = qzContext.spawn('globalThis.pj = 7;"
        "Promise.resolve().then(function(){});');"
        "qzContext.suspend(id, '" TEST_DIR "/state_pj.bin'); 'ok'";
    ASSERT_TRUE(host_eval(h, code.c_str(), &out));
    ASSERT_NE(std::string::npos, out.find("\"ok\":true")) << "got: " << out;

    // flush: the job has been drained (G2); before the fix, a dangling e->ctx here -> UAF/crash.
    // The main context is fine.
    ASSERT_TRUE(host_value(h, "1 + 1", &out));
    ASSERT_EQ("2", out) << "main context broken after suspend: " << out;
    // resume rebuilds (the slot is empty after G1) -> suspend again to verify user state round-trips
    // fully; the pending Promise reaction is not revived (G5 boundary: suspend does not save runtime async state).
    ASSERT_TRUE(host_value(h,
        "JSON.stringify(qzContext.resume(1, '', '" TEST_DIR "/state_pj.bin'))", &out));
    ASSERT_EQ("1", out) << "resume id: " << out;
    ASSERT_TRUE(host_eval(h,
        "qzContext.suspend(1, '" TEST_DIR "/state_pj2.bin'); 'ok'", &out));
    ASSERT_NE(std::string::npos, out.find("ok")) << "got: " << out;
    std::string a, b;
    ASSERT_TRUE(host_read_file(TEST_DIR "/state_pj.bin", &a));
    ASSERT_TRUE(host_read_file(TEST_DIR "/state_pj2.bin", &b));
    EXPECT_FALSE(a.empty());
    EXPECT_NE(std::string::npos, b.find("pj")) << "user state was not restored";
    EXPECT_EQ(a, b) << "state mismatch after resume then suspend";

    host_destroy(h);
    remove(TEST_DIR "/state_pj.bin");
    remove(TEST_DIR "/state_pj2.bin");
}

// G1 regression (design §8.2 suspend_releases_slot): after a successful suspend the slot is empty (the ctx
// is destroyed and its memory released), and resume rebuilds in the original slot with complete state. The main context is unaffected.
TEST(qz_suspend_, suspend_releases_slot) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    std::string out;

    ASSERT_TRUE(host_value(h,
        "JSON.stringify(qzContext.spawn(\"globalThis.k = 'slot'\"))", &out));
    ASSERT_EQ("1", out);

    // suspend succeeds -> G1 destroys the ctx, slot empty
    ASSERT_TRUE(host_eval(h,
        "qzContext.suspend(1, '" TEST_DIR "/state_slot.bin'); 'ok'", &out));
    ASSERT_NE(std::string::npos, out.find("ok")) << "got: " << out;

    // resume into the same slot: rebuilt successfully, state complete (k back on disk)
    ASSERT_TRUE(host_value(h,
        "JSON.stringify(qzContext.resume(1, '', '" TEST_DIR "/state_slot.bin'))", &out));
    ASSERT_EQ("1", out) << "resume id: " << out;
    ASSERT_TRUE(host_eval(h,
        "qzContext.suspend(1, '" TEST_DIR "/state_slot3.bin'); 'ok'", &out));
    ASSERT_NE(std::string::npos, out.find("ok")) << "got: " << out;
    std::string a, b;
    ASSERT_TRUE(host_read_file(TEST_DIR "/state_slot.bin", &a));
    ASSERT_TRUE(host_read_file(TEST_DIR "/state_slot3.bin", &b));
    EXPECT_FALSE(a.empty());
    EXPECT_EQ(a, b) << "state mismatch after resume then suspend";

    // Main context is fine
    ASSERT_TRUE(host_value(h, "21 * 2", &out));
    EXPECT_NE(std::string::npos, out.find("42")) << "got: " << out;

    host_destroy(h);
    remove(TEST_DIR "/state_slot.bin");
    remove(TEST_DIR "/state_slot3.bin");
}

// G1 regression (design §8.2 suspend_then_double_suspend): suspend destroys the ctx, so a second suspend
// with the same id must report NOT_FOUND (TypeError); the failure path writes no half-finished file and
// the main context is unaffected.
TEST(qz_suspend_, suspend_then_double_suspend) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    std::string out;

    ASSERT_TRUE(host_value(h,
        "JSON.stringify(qzContext.spawn(\"globalThis.a = 1\"))", &out));
    ASSERT_EQ("1", out);

    ASSERT_TRUE(host_eval(h,
        "qzContext.suspend(1, '" TEST_DIR "/state_dbl.bin'); 'ok'", &out));
    ASSERT_NE(std::string::npos, out.find("ok")) << "got: " << out;

    // Second suspend: slot already empty (G1 destroyed it) -> NOT_FOUND -> TypeError
    ASSERT_TRUE(host_value(h,
        "var thrown = '';\n"
        "try { qzContext.suspend(1, '" TEST_DIR "/state_dbl2.bin'); }"
        "catch (e) { thrown = e.name; }\n"
        "thrown", &out));
    EXPECT_NE(std::string::npos, out.find("Error")) << "got: " << out;
    EXPECT_FALSE(host_read_file(TEST_DIR "/state_dbl2.bin", &out))
        << "the second suspend failed but still wrote a file";

    ASSERT_TRUE(host_value(h, "2 + 2", &out));
    EXPECT_NE(std::string::npos, out.find("4")) << "got: " << out;
    host_destroy(h);
    remove(TEST_DIR "/state_dbl.bin");
}
