// test_qz_gtest.cpp -- core host contract suite (execution model A)
// Drives a real qzjs thread + mock_libuv loop through the new public API
// (qz_create / qz_post_message / qz_destroy); messages come back via message_cb.
#include "test_host.h"
#include <thread>
#include <vector>
#include <set>
#include <cstdlib>

TEST(qz_create, creates_ready_runtime) {
    HostCtx *h = host_create();       // no script: only verify create neither blocks nor fails
    ASSERT_NE(nullptr, h);
    host_destroy(h);
}

TEST(qz_create, null_config_rejected) {
    EXPECT_EQ(nullptr, qz_create(nullptr));
}

TEST(qz_create, initial_script_exception_fails_create) {
    qz_config_t cfg; qz_config_init(&cfg); cfg.initial_script = "throw new Error('boom');";
    EXPECT_EQ(nullptr, qz_create(&cfg));   // eval exception -> ready_err -> NULL
}

TEST(qz_post_message, host_message_roundtrip) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    const char *json = "{\"cmd\":\"echo\",\"data\":{\"a\":1}}";
    ASSERT_EQ(0, qz_post_message(h->rt, json, strlen(json)));
    std::string out;
    ASSERT_TRUE(host_wait_msg(h, &out));
    ASSERT_EQ("{\"a\":1}", out);              // echo comes back verbatim
    host_destroy(h);
}

TEST(qz_post_message, eval_via_command_channel) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    std::string out;
    ASSERT_TRUE(host_eval(h, "1 + 2", &out));
    ASSERT_NE(std::string::npos, out.find("\"v\":\"3\""));
    host_destroy(h);
}

TEST(host_, wait_thread_exit) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    host_destroy(h);                        // destroy blocks until the thread exits (a completed join proves it)
    SUCCEED();
}

TEST(host_, message_thread_safety) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    const int N = 8, PER = 200;                       // 1600 echo messages, data = 0..1599 unique
    std::vector<std::thread> ts;
    std::atomic<int> push_fail{0};
    for (int i = 0; i < N; i++) ts.emplace_back([h, i, &push_fail]{
        for (int k = 0; k < PER; k++) {
            std::string s = "{\"cmd\":\"echo\",\"data\":" + std::to_string(i*PER+k) + "}";
            if (qz_post_message(h->rt, s.data(), s.size()) != 0) push_fail++;
        }
    });
    /* Collect all echo replies. The multi-slot inbox ensures each is consumed; content check = each 0..1599
     * appears exactly once (no duplicates, no gaps, no overwrites), which is the strict criterion for "no lost messages". */
    std::set<int> got;
    std::string out;
    auto t0 = std::chrono::steady_clock::now();
    while ((int)got.size() < N * PER) {
        if (host_wait_msg(h, &out, 2000)) got.insert(std::atoi(out.c_str()));
        else if (std::chrono::steady_clock::now() - t0 > std::chrono::seconds(20)) break;
    }
    for (auto &t : ts) t.join();
    ASSERT_EQ(0, push_fail.load());                   // all messages pushed successfully

    /* After draining late messages, verify the command channel is still healthy (the probe content must really be the result of 40+2). */
    while (host_wait_msg(h, &out, 200)) got.insert(std::atoi(out.c_str()));
    std::string probe;
    ASSERT_TRUE(host_eval(h, "40 + 2", &probe, 2000));
    ASSERT_NE(std::string::npos, probe.find("\"v\":\"42\""));
    host_destroy(h);

    ASSERT_EQ(N * PER, (int)got.size());              // all 1600 arrived, no duplicates
    for (int i = 0; i < N * PER; i++) ASSERT_TRUE(got.count(i)) << "missing echo " << i;
}

TEST(pal_fs, read_sync_rejects_traversal) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    std::string out;

    /* a ".." component must be rejected before fopen (synchronous reads and async fs ops go through the same guard) */
    ASSERT_TRUE(host_value(h,
        "(() => { try { __native__.fsReadSync('../etc/passwd'); return 'NO_THROW'; }"
        " catch (e) { return e.message; } })()", &out));
    ASSERT_EQ("Path traversal detected", out);

    /* an ordinary relative path does not trigger the guard (a missing file is an open error, not traversal) */
    ASSERT_TRUE(host_value(h,
        "(() => { try { __native__.fsReadSync('no_such_file_xyz'); return 'NO_THROW'; }"
        " catch (e) { return e.message; } })()", &out));
    ASSERT_NE("Path traversal detected", out);
    host_destroy(h);
}

/* Verify the wait_idle API exists and is safe alongside destroy: after requesting idle exit, the thread
 * tears down automatically once the loop is empty, and the destroy-side join returns immediately (shutting_down is set),
 * with no deadlock/double free. End-to-end assertions of the async exit semantics are covered by the CLI-level fork tests. */
TEST(qz_wait_idle, api_available_and_teardown_safe) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    qz_wait_idle(h->rt);          /* request idle exit */
    host_destroy(h);                /* destroy coexists with wait_idle: join is safe */
    SUCCEED();
}

/* F4 security audit: qz_msg_push's allocation size (sizeof + len + 1) must reject
 * overflow -- len can theoretically reach SIZE_MAX, and if accepted it would malloc a small block then memcpy out of bounds. */
TEST(qz_msg_push, rejects_alloc_overflow) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    EXPECT_EQ(-1, qz_msg_push(h->rt, "x", (size_t)-1, 0, 0));
    EXPECT_EQ(-1, qz_msg_push(h->rt, "x", (size_t)-2, 0, 0));
    /* a normal small message still enqueues successfully */
    EXPECT_EQ(0, qz_msg_push(h->rt, "ok", 2, 0, 0));
    host_destroy(h);
}

/* Deterministic random source (brain/pages/qzvm-qzjs-layering.md constraint 3): qz_config_t.random_seed
 * is injected via JS_SetRandomSeed (engine patch) in qz_runtime_init -> Math.random() is step-by-step
 * reproducible. This is the precondition for "same input + same explicit drive sequence -> bit-identical output": under
 * clock seeding (random_seed == 0) Math.random() differs on every run. */
TEST(qz_config, random_seed_makes_math_random_reproducible) {
    const char *expr = "[Math.random(),Math.random(),Math.random()].join(',')";
    std::string a, b, c;
    {
        HostCtx *h = host_create_seeded(0x5EED1234ULL);
        ASSERT_NE(nullptr, h);
        ASSERT_TRUE(host_eval(h, expr, &a));
        host_destroy(h);
    }
    {
        HostCtx *h = host_create_seeded(0x5EED1234ULL);   // same seed -> same sequence
        ASSERT_NE(nullptr, h);
        ASSERT_TRUE(host_eval(h, expr, &b));
        host_destroy(h);
    }
    {
        HostCtx *h = host_create_seeded(0x5EED9999ULL);   // different seed -> different sequence
        ASSERT_NE(nullptr, h);
        ASSERT_TRUE(host_eval(h, expr, &c));
        host_destroy(h);
    }
    EXPECT_EQ(a, b);
    EXPECT_NE(a, c);
    EXPECT_FALSE(a.empty());
}

/* Heap hard limit (constraint 3): qz_config_t.memory_limit is passed through
 * to JS_SetMemoryLimit in qz_runtime_init -> the engine fails allocations over the limit. Negative control: the same expression without
 * a limit must succeed -- otherwise you cannot assert the failure was caused by the limit.
 *
 * The assertion is "did not succeed" rather than "got an OOM error": the engine's OOM is a quickjs-ng
 * uncatchable error (`is_uncatchable_error`, see the memory_limit note in qzjs.h),
 * which a script's try/catch cannot catch, and qzjs's inbound dispatch swallows unhandled dispatch exceptions, so today
 * there is **no reply at all**. This assertion holds both for "silent today" and "changed to an error frame later". */
TEST(qz_config, memory_limit_fails_oversized_allocation) {
    /* Under a 64MiB limit: a 256MiB ArrayBuffer must be unobtainable; the same expression without a limit
     * must succeed (negative control). The limit is generous -- the runtime itself has to run within 64MiB. */
    const char *expr = "new ArrayBuffer(256*1024*1024).byteLength";
    {
        HostCtx *h = host_create_limited(64u << 20);
        ASSERT_NE(nullptr, h);
        std::string limited;
        bool got = host_eval(h, expr, &limited, 3000);
        EXPECT_FALSE(got && limited.find("\"ok\":true") != std::string::npos)
            << "the limit did not take effect: 256MiB allocation succeeded (" << limited << ")";
        /* Liveness: no reply must really mean "rejected", not that the RT died. */
        std::string alive;
        ASSERT_TRUE(host_eval(h, "1+1", &alive));
        EXPECT_NE(std::string::npos, alive.find("\"v\":\"2\""));
        host_destroy(h);
    }
    {
        HostCtx *h = host_create_limited(0);   // 0 = no limit
        ASSERT_NE(nullptr, h);
        std::string unlimited;
        ASSERT_TRUE(host_eval(h, expr, &unlimited));
        EXPECT_NE(std::string::npos, unlimited.find("268435456"));   // negative control
        host_destroy(h);
    }
}

/* navigator.hardwareConcurrency: standard read-only snapshot. Host value is
 * honored outside strict mode; strict mode hides topology and returns 1. */
TEST(qz_config, hardware_concurrency_snapshot_and_strict_downgrade) {
    std::string v;
    {
        HostCtx *h = host_create_hardware(7);
        ASSERT_NE(nullptr, h);
        ASSERT_TRUE(host_value(h, "navigator.hardwareConcurrency", &v));
        EXPECT_EQ("7", v);
        ASSERT_TRUE(host_value(h,
            "navigator.hardwareConcurrency = 99; navigator.hardwareConcurrency", &v));
        EXPECT_EQ("7", v);
        host_destroy(h);
    }
    {
        HostCtx *h = host_create_strict_bare();
        ASSERT_NE(nullptr, h);
        ASSERT_TRUE(host_value(h, "navigator.hardwareConcurrency", &v));
        EXPECT_EQ("1", v);
        host_destroy(h);
    }
    {
        HostCtx *h = host_create();
        ASSERT_NE(nullptr, h);
        ASSERT_TRUE(host_value(h, "navigator.hardwareConcurrency", &v));
        EXPECT_TRUE(v == "1" || (v.size() > 0 && v.find_first_not_of("0123456789") == std::string::npos))
            << "got: " << v;
        host_destroy(h);
    }
}

/* Trusted host -> runtime config over postMessage: reserved qzjs/config
 * messages are consumed in C and update the read-only navigator snapshot. */
TEST(qz_config, runtime_config_post_message_updates_hardware_concurrency) {
    HostCtx *h = host_create_hardware(2);
    ASSERT_NE(nullptr, h);
    const char *msg = "{\"qzjs\":1,\"config\":{\"hardwareConcurrency\":5}}";
    ASSERT_EQ(0, qz_post_message(h->rt, msg, strlen(msg)));
    std::string m;
    ASSERT_TRUE(host_wait_msg(h, &m)) << "missing config receipt";
    EXPECT_NE(std::string::npos, m.find("\"ok\":true")) << "got: " << m;
    std::string v;
    ASSERT_TRUE(host_value(h, "navigator.hardwareConcurrency", &v));
    EXPECT_EQ("5", v);
    host_destroy(h);
}

/* Outbound provenance metadata: script postMessage is marked script/main,
 * runtime receipts are marked runtime/main. */
TEST(qz_config, outbound_message_source_context_metadata) {
    {
        HostCtx *h = new HostCtx();
        qz_config_t cfg;
        qz_config_init(&cfg);
        cfg.initial_script = "postMessage('meta-hello');";
        h->rt = qz_create(&cfg);
        ASSERT_NE(nullptr, h->rt);
        char *json = nullptr; size_t len = 0;
        qz_message_meta_t meta = { -1, -1, -1 };
        ASSERT_EQ(0, qz_recv_message_ex(h->rt, &json, &len, &meta, 2000));
        EXPECT_STREQ("\"meta-hello\"", json);
        EXPECT_EQ(QZ_MESSAGE_SOURCE_SCRIPT, meta.source);
        EXPECT_EQ(QZ_MESSAGE_CONTEXT_MAIN, meta.context);
        EXPECT_EQ(0, meta.worker_id);
        qz_free_message(json);
        host_destroy(h);
    }
    {
        HostCtx *h = host_create_hardware(2);
        ASSERT_NE(nullptr, h);
        const char *msg = "{\"qzjs\":1,\"config\":{\"hardwareConcurrency\":3}}";
        ASSERT_EQ(0, qz_post_message(h->rt, msg, strlen(msg)));
        char *json = nullptr; size_t len = 0;
        qz_message_meta_t meta = { -1, -1, -1 };
        ASSERT_EQ(0, qz_recv_message_ex(h->rt, &json, &len, &meta, 2000));
        EXPECT_NE(std::string::npos, std::string(json ? json : "").find("\"ok\":true"));
        EXPECT_EQ(QZ_MESSAGE_SOURCE_RUNTIME, meta.source);
        EXPECT_EQ(QZ_MESSAGE_CONTEXT_MAIN, meta.context);
        qz_free_message(json);
        host_destroy(h);
    }
}
