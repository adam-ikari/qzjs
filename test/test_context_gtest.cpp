// test_context_gtest.cpp -- Task 5: multi-context JS API (qzContext)
//
// The host only sees the main context; child contexts are created by qzContext.spawn (returning a ctx id),
// destroy frees the slot, and suspend/resume is covered in test_suspend_gtest.cpp.
// Everything is driven through the host_eval command channel; a child context never talks to the host directly (to avoid a synchronous
// postMessage from a child context during an eval scrambling reply matching).
#include "test_host.h"

// spawn returns the first free slot (the main context occupies slot 0 -> child context id = 1); a child context's
// globals do not leak into the main context; the main context is unaffected and keeps working.
TEST(context_, spawn_isolation) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    std::string out;

    std::string spawnCode =
        "JSON.stringify(qzContext.spawn(" + JSON_string("globalThis.y = 5;") + "))";
    ASSERT_TRUE(host_value(h, spawnCode.c_str(), &out));
    EXPECT_EQ("1", out) << "got: " << out;

    ASSERT_TRUE(host_value(h, "typeof globalThis.y", &out));
    EXPECT_EQ("undefined", out) << "got: " << out;

    ASSERT_TRUE(host_value(h, "1 + 1", &out));
    EXPECT_NE(std::string::npos, out.find("2")) << "got: " << out;
    host_destroy(h);
}

// destroy frees the slot: after destroy(1), spawn reuses the same id; the main context still works.
TEST(context_, spawn_destroy_reuse_slot) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    std::string out;

    ASSERT_TRUE(host_value(h,
        "JSON.stringify(qzContext.spawn('globalThis.a = 1;'))", &out));
    EXPECT_EQ("1", out) << "got: " << out;

    ASSERT_TRUE(host_value(h,
        "qzContext.destroy(1); JSON.stringify(qzContext.spawn('globalThis.b = 2;'))", &out));
    EXPECT_EQ("1", out) << "got: " << out;

    ASSERT_TRUE(host_value(h, "1 + 2", &out));
    EXPECT_NE(std::string::npos, out.find("3")) << "got: " << out;
    host_destroy(h);
}

// Suspending the running main context (active=0) is rejected (QZ_ERR_BUSY) -- you cannot destroy/suspend
// the context you are running in; the error propagates to the caller via throw.
TEST(context_, cannot_suspend_active_ctx) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    std::string out;

    ASSERT_TRUE(host_eval(h,
        "var rejected = false;"
        "try { qzContext.suspend(0, ''); } catch (e) { rejected = true; }"
        "JSON.stringify(rejected)", &out));
    ASSERT_NE(std::string::npos, out.find("true")) << "got: " << out;

    ASSERT_TRUE(host_value(h, "2 + 3", &out));
    EXPECT_NE(std::string::npos, out.find("5")) << "got: " << out;
    host_destroy(h);
}
