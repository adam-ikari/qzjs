// test_multi_instance_gtest.cpp -- M-R1 multi-instance lifecycle regression (§13/§13.4)
//
// N qz_t live in one host process (each with its own qz_create/destroy lifecycle,
// unaware of each other). M-R1 is not a new mechanism but an audit + constraint statement + regression proof:
//   1. two instances interleave eval/postMessage without crosstalk; after one is destroyed the other keeps sending and receiving.
//   2. the wait_idle -> destroy sequence does not re-join an already exited thread (a double pthread_join is UB;
//      M-R1 G2 fix: thread_joined tracking).
//   3. port ids are globally unique across instances (a process-level atomic counter, bridge.c g_qz_next_port_id).
//   4. the global state audit table is in src/base/qz_rt.h (M-R1 §13.2).
//
// The regression for rejecting a second instance under the DAP stdio single-channel constraint is in test_dap_gtest.cpp
// (DapDebugger.StdioConflictSecondInstanceRejected, built with QZ_BUILD_DEBUGGER).
#include "test_host.h"

#ifdef QZ_USE_MOCK_LIBUV
#include "base/qz_rt.h"
#endif
#include <string>

// 1) two instances interleaving eval (eval is the postMessage->message_cb path): each one's
//    globalThis is independent; after one is destroyed the other keeps sending and receiving.
TEST(multi_instance, interleaved_lifecycle_no_crosstalk)
{
    HostCtx *a = host_create();
    HostCtx *b = host_create();
    ASSERT_NE(nullptr, a);
    std::string va, vb;
    // their global states are mutually invisible (independent JSRuntimes)
    ASSERT_TRUE(host_value(a, "globalThis.__mri__ = 1; globalThis.__mri__", &va));
    ASSERT_TRUE(host_value(b, "globalThis.__mri__ = 2; globalThis.__mri__", &vb));
    EXPECT_EQ("1", va);
    EXPECT_EQ("2", vb);

    // interleaved progress, each state monotonic
    ASSERT_TRUE(host_value(a, "++globalThis.__mri__", &va));
    ASSERT_TRUE(host_value(b, "++globalThis.__mri__", &vb));
    EXPECT_EQ("2", va);
    EXPECT_EQ("3", vb);

    // destroy a, b keeps working normally (§13.4: one destroyed, the other continues)
    host_destroy(a);
    ASSERT_TRUE(host_value(b, "globalThis.__mri__ * 10", &vb));
    EXPECT_EQ("30", vb);
    host_destroy(b);
}

// 2) wait_idle -> destroy: exactly one join. Before the fix, destroy would run
//    uv_thread_join again on an already joined handle (bare pthread_join, UB -- on glibc usually showing up as
//    ESRCH/EINVAL, the handle memory may already be freed with the thread descriptor).
TEST(multi_instance, wait_idle_then_destroy_joins_once)
{
    HostCtx *h = host_create();
    std::string v;
    ASSERT_TRUE(host_value(h, "40+2", &v));
    EXPECT_EQ("42", v);

    qz_wait_idle(h->rt);   // the thread exits on idle + join
#ifdef QZ_USE_MOCK_LIBUV
    EXPECT_EQ(1, __atomic_load_n(&h->rt->thread_joined, __ATOMIC_ACQUIRE));
#endif
    host_destroy(h);         // before the fix: a second join on an exited thread (UB)
}

// 3) port ids are globally unique across instances: the allocator is a process-level atomic counter, and concurrent
//    portCreate across instances must not collide (a collision = messages routed to the wrong place).
TEST(multi_instance, port_ids_unique_across_instances)
{
    HostCtx *a = host_create();
    HostCtx *b = host_create();
    ASSERT_NE(nullptr, a);
    ASSERT_NE(nullptr, b);

    std::string va, vb;
    ASSERT_TRUE(host_value(a, "globalThis.__native__.portCreate().id1", &va));
    ASSERT_TRUE(host_value(b, "globalThis.__native__.portCreate().id1", &vb));
    EXPECT_FALSE(va.empty());
    EXPECT_FALSE(vb.empty());
    EXPECT_NE(va, vb);   // globally unique

    host_destroy(a);
    host_destroy(b);
}
