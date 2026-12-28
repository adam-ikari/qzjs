// test_context_worker_composition_gtest.cpp -- M-R2 multi-RT composition model (§14)
//
// Two orthogonal composition primitives coexist inside a single qz_t:
//   context -- context.c, multiple JSContexts in one JSRuntime heap (rt->contexts[])
//   worker  -- the rt->workers[] slot table + an independent message-loop execution domain
//
// This suite tests only **composition semantics** (single-axis cases live in test_context_gtest.cpp /
// test_suspend_gtest.cpp / test_worker_gtest.cpp). Spec SSOT:
// the 2026-09-04 multi-process model design doc in git history
//
//   14.1 two orthogonal composition primitives: context and worker each hang off rt (not worker off ctx)
//   14.2 the orthogonality rule: workers belong to rt, not to a context -- all contexts of one rt share
//        the same workers table; suspending/destroying a context does not touch workers (their queued messages dispatch as usual),
//        worker lifetimes follow only rt; the host only sees the main context
//   14.3 verification gate: ctx suspend/resume interleaved with worker postMessage without deadlock; after ctx
//        destroy worker messages still dispatch; a whole-tree destroy (rt -> workers terminate ->
//        contexts reclaimed) is clean in one go
//
// Worker backend: THREAD (the only reachable backend in a mock build; bridge.c pal.workerBackend is
// always 'thread' under QZ_USE_MOCK_LIBUV). For the same scenario on the PROCESS backend see
// test/test_mr2_composition_e2e.sh (real processes, QZ_WORKER_BACKEND=process).
#include "test_host.h"
#include <string>
#include <cstdio>
#include <cstdlib>


/* IN_PROC control-plane host: ctx_count / worker_count in the metrics reply are the public observable
 * entry for "contexts xN and workers xN hanging side by side on one rt" (§14.1, two tables). */
static HostCtx *host_create_ctl_plane(int plane) {
    auto *h = new HostCtx();
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = kTestBootstrap;
    cfg.control_plane = plane;
    h->rt = qz_create(&cfg);
    if (!h->rt) {
        delete h;
        return nullptr;
    }
    return h;
}

/* An integer field in the metrics reply (flat JSON, like "worker_count":2); -1 on failure. */
static int metrics_int(HostCtx *h, const char *correl, const char *field) {
    char cmd[128];
    snprintf(cmd, sizeof cmd, "{\"op\":\"metrics\",\"correl\":\"%s\"}", correl);
    if (host_control(h, cmd) != 0) return -1;
    std::string out;
    if (!host_wait_ctl(h, correl, &out)) return -1;
    std::string key = std::string("\"") + field + "\":";
    size_t p = out.find(key);
    if (p == std::string::npos) return -1;
    return atoi(out.c_str() + p + key.size());
}

/* Create an echo worker in the main context and hook up onmessage: echoes go out verbatim via the host message_cb.
 * When tag >= 0 the echo is wrapped as {w:tag, v:data}, so the source is distinguishable with several workers. */
static std::string worker_setup(const char *var, int tag) {
    std::string s = std::string("globalThis.") + var +
                    " = new Worker('file://" TEST_DIR "/worker_echo.js');\n";
    s += std::string("globalThis.") + var + ".onmessage = function (e) { postMessage(";
    if (tag < 0) {
        s += "e.data";
    } else {
        s += "{w: " + std::to_string(tag) + ", v: e.data}";
    }
    s += "); };\n";
    return s;
}


/* -- 1. §14.1/§14.2: contexts x2 and workers x2 coexist orthogonally --
 * The two composition primitives each form a domain: child context globals are mutually invisible and do not leak into the main context; the two
 * workers' message domains do not mix; both rt-level tables are accounted at once (ctx_count=3 / worker_count=2). */
TEST(composition_, contexts_and_workers_coexist_orthogonally) {
    HostCtx *h = host_create_ctl_plane(QZ_CONTROL_IN_PROC);
    ASSERT_NE(nullptr, h);
    std::string out;

    /* 2 child contexts (in the same JSRuntime heap, each with its own globals) */
    ASSERT_TRUE(host_value(h,
        "JSON.stringify([qzContext.spawn('globalThis.tag = \"c1\";'),"
        " qzContext.spawn('globalThis.tag = \"c2\";')])", &out));
    EXPECT_EQ("[1,2]", out) << out;

    /* 2 workers (each its own message-loop execution domain), echoing with a source tag */
    std::string setup = worker_setup("w1", 1) + worker_setup("w2", 2) +
                        "w1.postMessage('one-a'); w2.postMessage('two-b'); 'posted'";
    ASSERT_TRUE(host_eval(h, setup.c_str(), &out));
    EXPECT_NE(std::string::npos, out.find("posted")) << out;

    bool seen1 = false, seen2 = false;
    for (int i = 0; i < 2; i++) {
        ASSERT_TRUE(host_wait_msg(h, &out)) << "worker echo #" << i + 1;
        if (out.find("\"w\":1") != std::string::npos) {
            EXPECT_NE(std::string::npos, out.find("one-a")) << out;
            seen1 = true;
        } else if (out.find("\"w\":2") != std::string::npos) {
            EXPECT_NE(std::string::npos, out.find("two-b")) << out;
            seen2 = true;
        } else {
            FAIL() << "unexpected message: " << out;
        }
    }
    EXPECT_TRUE(seen1) << "worker 1 did not echo";
    EXPECT_TRUE(seen2) << "worker 2 did not echo";

    /* The host only sees the main context: child context globals do not leak (§14.2) */
    ASSERT_TRUE(host_value(h, "typeof globalThis.tag", &out));
    EXPECT_EQ("undefined", out) << out;

    /* Both axes are accounted on rt at once (siblings, not nested) */
    EXPECT_EQ(3, metrics_int(h, "c1", "ctx_count"));
    EXPECT_EQ(2, metrics_int(h, "c1w", "worker_count"));

    host_destroy(h);   /* destroy the whole tree with 2 ctx + 2 worker present */
}

/* -- 2. §14.2: suspending/resuming a child context does not touch workers --
 * Suspend = the ctx slot disappears (state goes to disk), resume = the slot is rebuilt. Worker lifetimes follow only rt:
 * they keep sending and receiving throughout; after resume the ctx state is correct (byte level) and unaffected by worker messages. */
TEST(composition_, ctx_suspend_resume_leaves_workers_untouched) {
    HostCtx *h = host_create_ctl_plane(QZ_CONTROL_IN_PROC);
    ASSERT_NE(nullptr, h);
    std::string out;
    const char *state_a = TEST_DIR "/state_mr2_a.bin";
    const char *state_b = TEST_DIR "/state_mr2_b.bin";
    remove(state_a);
    remove(state_b);

    std::string setup = worker_setup("w", -1) +
                        "qzContext.spawn('globalThis.keep = 41;'); 'ok'";
    ASSERT_TRUE(host_eval(h, setup.c_str(), &out));
    EXPECT_EQ(2, metrics_int(h, "m1", "ctx_count"));
    EXPECT_EQ(1, metrics_int(h, "m1w", "worker_count"));

    /* baseline round trip */
    ASSERT_TRUE(host_eval(h, "w.postMessage('before'); 'p'", &out));
    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("before")) << out;

    /* suspend the child context: its slot disappears, worker slots are unaffected */
    std::string suspend_a = "qzContext.suspend(1, '" + std::string(state_a) + "'); 'ok'";
    ASSERT_TRUE(host_eval(h, suspend_a.c_str(), &out));
    EXPECT_NE(std::string::npos, out.find("ok")) << out;
    EXPECT_EQ(1, metrics_int(h, "m2", "ctx_count"));
    EXPECT_EQ(1, metrics_int(h, "m2w", "worker_count")) << "ctx suspension affected the worker";

    /* the worker keeps working during the suspension */
    ASSERT_TRUE(host_eval(h, "w.postMessage('during'); 'p'", &out));
    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("during")) << out;

    /* resume: the state comes entirely from disk (empty init script) */
    std::string resume = "JSON.stringify(qzContext.resume(1, '', '" +
                         std::string(state_a) + "'))";
    ASSERT_TRUE(host_value(h, resume.c_str(), &out));
    EXPECT_EQ("1", out) << out;
    EXPECT_EQ(2, metrics_int(h, "m3", "ctx_count"));

    /* the worker works as usual after the resume */
    ASSERT_TRUE(host_eval(h, "w.postMessage('after'); 'p'", &out));
    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("after")) << out;

    /* After resume the ctx state is correct: suspend again -> both captures are byte-identical (worker traffic leaves no trace) */
    std::string suspend_b = "qzContext.suspend(1, '" + std::string(state_b) + "'); 'ok'";
    ASSERT_TRUE(host_eval(h, suspend_b.c_str(), &out));
    EXPECT_NE(std::string::npos, out.find("ok")) << out;
    std::string a, b;
    ASSERT_TRUE(host_read_file(state_a, &a));
    ASSERT_TRUE(host_read_file(state_b, &b));
    EXPECT_FALSE(a.empty());
    EXPECT_EQ(a, b) << "ctx state differs after suspend/resume across worker messages";

    remove(state_a);
    remove(state_b);
    host_destroy(h);
}

/* -- 3. §14.3: worker messages still dispatch after ctx destroy --
 * Destroying a child context does not touch the rt-level workers table; messages already queued for the worker keep dispatching
 * to the main context (the host-visible surface), and the main context itself keeps working. */
TEST(composition_, ctx_destroy_leaves_workers_dispatching) {
    HostCtx *h = host_create_ctl_plane(QZ_CONTROL_IN_PROC);
    ASSERT_NE(nullptr, h);
    std::string out;

    ASSERT_TRUE(host_eval(h, worker_setup("w", -1).c_str(), &out));
    ASSERT_TRUE(host_value(h,
        "JSON.stringify(qzContext.spawn('globalThis.gone = 1;'))", &out));
    EXPECT_EQ("1", out) << out;
    EXPECT_EQ(2, metrics_int(h, "m1", "ctx_count"));
    EXPECT_EQ(1, metrics_int(h, "m1w", "worker_count"));

    ASSERT_TRUE(host_value(h, "qzContext.destroy(1); 'ok'", &out));
    EXPECT_EQ(1, metrics_int(h, "m2", "ctx_count"));
    EXPECT_EQ(1, metrics_int(h, "m2w", "worker_count")) << "ctx destruction affected the worker";

    /* messages dispatch as usual after the destroy (enqueue -> echo -> host) */
    ASSERT_TRUE(host_eval(h, "w.postMessage('after-destroy'); 'p'", &out));
    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("after-destroy")) << out;

    ASSERT_TRUE(host_value(h, "2 + 3", &out));
    EXPECT_EQ("5", out) << out;

    host_destroy(h);
}

/* -- 4. §14.3: interleaving ctx suspend/resume with worker postMessage without deadlock --
 * Interleaved within one eval: postMessage('seq-1') -> suspend -> postMessage('seq-2') ->
 * resume -> postMessage('seq-3'). Returning from eval means no deadlock; worker-side FIFO ordering is kept
 * (the three echoes in send order), and the ctx state stays byte-reproducible after the interleaving. */
TEST(composition_, interleaved_postmessage_across_suspend_resume) {
    HostCtx *h = host_create_ctl_plane(QZ_CONTROL_IN_PROC);
    ASSERT_NE(nullptr, h);
    std::string out;
    const char *state_a = TEST_DIR "/state_mr2_i1.bin";
    const char *state_b = TEST_DIR "/state_mr2_i2.bin";
    remove(state_a);
    remove(state_b);

    std::string code = worker_setup("w", -1);
    code += "qzContext.spawn('globalThis.n = 7;');\n";
    code += "w.postMessage('seq-1');\n";
    code += "qzContext.suspend(1, '" + std::string(state_a) + "');\n";
    code += "w.postMessage('seq-2');\n";
    code += "qzContext.resume(1, '', '" + std::string(state_a) + "');\n";
    code += "w.postMessage('seq-3');\n";
    code += "'interleaved'";
    /* Returning when the interleaving finishes: hanging (deadlock) would make this eval fail on timeout */
    ASSERT_TRUE(host_eval(h, code.c_str(), &out, 30000));
    EXPECT_NE(std::string::npos, out.find("interleaved")) << out;

    const char *want[3] = {"seq-1", "seq-2", "seq-3"};
    for (int i = 0; i < 3; i++) {
        ASSERT_TRUE(host_wait_msg(h, &out)) << "echo #" << i + 1;
        EXPECT_NE(std::string::npos, out.find(want[i]))
            << "worker message FIFO was scrambled (expected " << want[i] << "）：" << out;
    }

    EXPECT_EQ(2, metrics_int(h, "m1", "ctx_count"));
    EXPECT_EQ(1, metrics_int(h, "m1w", "worker_count"));

    /* the ctx state is still correct after the interleaving */
    std::string suspend_b = "qzContext.suspend(1, '" + std::string(state_b) + "'); 'ok'";
    ASSERT_TRUE(host_eval(h, suspend_b.c_str(), &out));
    EXPECT_NE(std::string::npos, out.find("ok")) << out;
    std::string a, b;
    ASSERT_TRUE(host_read_file(state_a, &a));
    ASSERT_TRUE(host_read_file(state_b, &b));
    EXPECT_FALSE(a.empty());
    EXPECT_EQ(a, b) << "ctx state differs after interleaved suspend/resume";

    remove(state_a);
    remove(state_b);
    host_destroy(h);
}

/* -- 5. §14.2: a worker created in a child context belongs to rt, not ctx --
 * The worker lands in the same rt-level table: after the child context that created it is destroyed the slot remains (lifetime follows only rt),
 * and a worker created later by the main context shares that table (counts add up side by side). */
TEST(composition_, worker_spawned_in_child_ctx_is_rt_owned) {
    HostCtx *h = host_create_ctl_plane(QZ_CONTROL_IN_PROC);
    ASSERT_NE(nullptr, h);
    std::string out;

    /* Create a worker in the child context's init script (the host cannot see that ctx, only the main context) */
    std::string spawn = "JSON.stringify(qzContext.spawn(" +
        JSON_string("globalThis.wc = new Worker('file://" TEST_DIR "/worker_idle.js');") +
        "))";
    ASSERT_TRUE(host_value(h, spawn.c_str(), &out));
    EXPECT_EQ("1", out) << out;
    EXPECT_EQ(2, metrics_int(h, "m1", "ctx_count"));
    EXPECT_EQ(1, metrics_int(h, "m1w", "worker_count"));

    /* Destroy the child context that created it: the worker slot remains (different axis, no rollback) */
    ASSERT_TRUE(host_value(h, "qzContext.destroy(1); 'ok'", &out));
    EXPECT_EQ(1, metrics_int(h, "m2", "ctx_count"));
    EXPECT_EQ(1, metrics_int(h, "m2w", "worker_count"))
        << "destroying the child context reclaimed the rt-level worker slot";

    /* The main context creates another worker: the same rt-level table, counts side by side */
    ASSERT_TRUE(host_eval(h, worker_setup("w2", -1).c_str(), &out));
    EXPECT_EQ(2, metrics_int(h, "m3", "worker_count"));
    ASSERT_TRUE(host_eval(h, "w2.postMessage('shared-table'); 'p'", &out));
    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("shared-table")) << out;

    /* The worker created by the child context is now unreferenced -- the whole-tree destroy reclaims it (test 6 checks this) */
    host_destroy(h);
}

/* -- 6. §14.3: whole-tree destroy (rt -> workers terminate -> contexts reclaimed) is clean in one go --
 * 2 contexts + 2 live workers (with messages still in flight at destroy) -> destroy does not hang, the
 * workers really are present beforehand (rt-level accounting), and afterwards the same process can rebuild the full composition tree. Hard evidence that worker execution
 * domains are reclaimed with the rt destroy is given by ASAN CI (detect_leaks=1) at process exit -- this test
 * only makes in-process deterministic observations (thread counts are disturbed by the library's lazily created threads and are unstable, so they are not asserted here). */
TEST(composition_, tree_destroy_with_live_workers_is_clean) {
    std::string out;

    long long t0 = mono_ms();
    {
        HostCtx *h = host_create_ctl_plane(QZ_CONTROL_IN_PROC);
        ASSERT_NE(nullptr, h);

        ASSERT_TRUE(host_value(h,
            "JSON.stringify([qzContext.spawn('globalThis.a = 1;'),"
            " qzContext.spawn('globalThis.b = 2;')])", &out));
        EXPECT_EQ("[1,2]", out) << out;
        ASSERT_TRUE(host_eval(h,
            (worker_setup("w1", -1) + worker_setup("w2", -1)).c_str(), &out));
        EXPECT_EQ(3, metrics_int(h, "m1", "ctx_count"));
        EXPECT_EQ(2, metrics_int(h, "m1w", "worker_count"));

        /* Messages in flight at destroy: send two, wait for only one, the other stays in the queue */
        ASSERT_TRUE(host_eval(h, "w1.postMessage('fly-1'); w2.postMessage('fly-2'); 'p'", &out));
        ASSERT_TRUE(host_wait_msg(h, &out));

        host_destroy(h);
    }
    long long dt = mono_ms() - t0;
    EXPECT_LT(dt, 10000) << "whole-tree destroy took " << dt << "ms (possibly hung)";

    /* After the composition tree is destroyed, the same process can rebuild it (no leftover global state stalling a second instance) */
    HostCtx *h2 = host_create();
    ASSERT_NE(nullptr, h2);
    ASSERT_TRUE(host_eval(h2, worker_setup("w", -1).c_str(), &out));
    ASSERT_TRUE(host_eval(h2, "w.postMessage('reborn'); 'p'", &out));
    ASSERT_TRUE(host_wait_msg(h2, &out));
    EXPECT_NE(std::string::npos, out.find("reborn")) << out;
    host_destroy(h2);
}
