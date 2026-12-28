// **Unit** test of the outbound mailbox queue (the core data structure of M-P7 itself)
//
// Why this layer exists: qz_out_push / qz_out_pop / qz_out_has_pending are visible in
// base/qz_rt.h, but **no test had ever touched them directly** -- M-P7's load-bearing
// structure was only exercised indirectly through the whole runtime (send message -> JS
// echo -> receive). That cannot test properties belonging to "the queue" rather than "the
// runtime", and those are exactly the ones easiest to break when changing things:
//
//   - FIFO order (does single-consumer head advancement really preserve order)
//   - pop on an empty queue returns NULL (not a stray pointer, not a crash)
//   - has_pending state transitions
//   - **idempotent** qz_mailbox_teardown: this round changed its implementation from
//     "gated by call count" to "reset head/tail/stub to the init state after draining",
//     because the drain loop only pushes head to the tail node and stub.q.next still
//     points at the first node on the chain, already freed -- without the reset that is a
//     dangling pointer, and a second teardown or any recheck touches freed memory. Nothing
//     had directly pinned this property before.
//   - **count integrity** with multiple producers and one consumer: order across producers
//     is unspecified (so order is not asserted), but "not one more, not one less, no lost
//     or duplicated content" must hold.
//
// These are pure queue properties: no JS, no event loop, no time -- that is what "unit" means.

#include "test_host.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

// Build the plainest runtime: only the mailbox must exist, no script and no control plane needed.
qz_t *make_bare_rt() {
    auto *cfg = new qz_config_t();
    qz_config_init(cfg);
    cfg->initial_script = "";
    cfg->control_plane = QZ_CONTROL_OFF;
    qz_t *rt = qz_create(cfg);
    delete cfg;
    return rt;
}

std::string frame_text(size_t i) {
    char b[64];
    int n = snprintf(b, sizeof b, "{\"i\":%zu}", i);
    return std::string(b, (size_t)n);
}

}  // namespace

// 1. FIFO: first in, first out; both content and order match item by item.
TEST(mailbox_queue, push_then_pop_is_fifo) {
    qz_t *rt = make_bare_rt();
    ASSERT_NE(nullptr, rt);

    const size_t kN = 64;
    for (size_t i = 0; i < kN; i++) {
        std::string f = frame_text(i);
        ASSERT_EQ(0, qz_out_push(rt, f.c_str(), f.size())) << "failed to enqueue message " << i;
    }
    ASSERT_TRUE(qz_out_has_pending(rt)) << "after enqueueing " << kN << " messages has_pending must be true";

    for (size_t i = 0; i < kN; i++) {
        qz_msg_t *m = qz_out_pop(rt);
        ASSERT_NE(nullptr, m) << "pop #" << i << " returned NULL (the queue emptied early)";
        EXPECT_EQ(frame_text(i), std::string(m->data, m->len))
            << "message " << i << " has the wrong content/order";
    }
    EXPECT_EQ(nullptr, qz_out_pop(rt)) << "pop after draining must return NULL";
    EXPECT_FALSE(qz_out_has_pending(rt)) << "has_pending must be false after draining";

    qz_destroy(rt);
}

// 2. Empty queue: pop returns NULL and has_pending is false -- no crash, no stray pointer.
//    (This is a precondition for "the host calls them even when there is no message".)
TEST(mailbox_queue, empty_queue_pops_null) {
    qz_t *rt = make_bare_rt();
    ASSERT_NE(nullptr, rt);
    for (int i = 0; i < 5; i++) {
        EXPECT_EQ(nullptr, qz_out_pop(rt)) << "pop #" << i << " on an empty queue must return NULL";
    }
    EXPECT_FALSE(qz_out_has_pending(rt));
    qz_destroy(rt);
}

// 3. has_pending transitions: after a push -> true, after one pop -> still true (more remain), after the last pop -> false.
TEST(mailbox_queue, has_pending_tracks_backlog) {
    qz_t *rt = make_bare_rt();
    ASSERT_NE(nullptr, rt);
    EXPECT_FALSE(qz_out_has_pending(rt)) << "a fresh one must have no backlog";

    std::string a = "{\"a\":1}", b = "{\"b\":2}";
    qz_out_push(rt, a.c_str(), a.size());
    EXPECT_TRUE(qz_out_has_pending(rt));
    qz_out_push(rt, b.c_str(), b.size());
    EXPECT_TRUE(qz_out_has_pending(rt));

    qz_msg_t *m = qz_out_pop(rt);
    ASSERT_NE(nullptr, m);
    EXPECT_EQ(a, std::string(m->data, m->len));
    EXPECT_TRUE(qz_out_has_pending(rt)) << "must still be true while one message remains";

    m = qz_out_pop(rt);
    ASSERT_NE(nullptr, m);
    EXPECT_FALSE(qz_out_has_pending(rt)) << "must become false after popping the last one";
    qz_destroy(rt);
}

// 4. **teardown idempotence** (the part changed this round). Draining leaves stub.q.next
//    pointing at a freed node -- a dangling pointer; the implementation was changed to reset
//    head/tail/stub to the init state after draining. Nothing pinned this property before:
//    a second teardown or any recheck would touch freed memory.
TEST(mailbox_queue, teardown_is_idempotent_and_resets_state) {
    qz_t *rt = make_bare_rt();
    ASSERT_NE(nullptr, rt);

    std::string a = "{\"a\":1}", b = "{\"b\":2}";
    qz_out_push(rt, a.c_str(), a.size());
    qz_out_push(rt, b.c_str(), b.size());

    qz_mailbox_teardown(rt);                       // first time: drain + close the fd
    EXPECT_FALSE(qz_out_has_pending(rt)) << "no backlog after teardown";
    EXPECT_EQ(nullptr, qz_out_pop(rt)) << "pop after teardown must cleanly return NULL";

    // The point: the second call must not step on the dangling pointer left by the first.
    qz_mailbox_teardown(rt);
    qz_mailbox_teardown(rt);

    // After the reset the queue must **still work** -- guaranteeing "no crash" is not enough, it must not be left broken.
    std::string c = "{\"c\":3}";
    ASSERT_EQ(0, qz_out_push(rt, c.c_str(), c.size())) << "enqueue should work after the reset";
    qz_msg_t *m = qz_out_pop(rt);
    ASSERT_NE(nullptr, m) << "pop should work after the reset";
    EXPECT_EQ(c, std::string(m->data, m->len));

    qz_destroy(rt);
}

// 5. Multiple producers + one consumer: order across producers is unspecified (so it is not
//    asserted), but **not one more, not one less, no lost or duplicated content** must hold --
//    that is the whole point of an MPSC queue.
TEST(mailbox_queue, multi_producer_count_and_content_integrity) {
    qz_t *rt = make_bare_rt();
    ASSERT_NE(nullptr, rt);

    const int kThreads = 4, kPer = 250;
    const int kTotal = kThreads * kPer;
    std::atomic<int> pushed{0};
    std::atomic<bool> producers_done{false};
    std::vector<std::thread> producers;
    for (int t = 0; t < kThreads; t++) {
        producers.emplace_back([rt, t, &pushed] {
            for (int i = 0; i < kPer; i++) {
                char b[64];
                int n = snprintf(b, sizeof b, "{\"p\":%d,\"i\":%d}", t, i);
                qz_out_push(rt, b, (size_t)n);
                pushed.fetch_add(1, std::memory_order_release);
            }
        });
    }

    /* qz_out_pop has no blocking form (it returns NULL when empty, that is the contract), so the consumer must "pop until it has everything,
     * waiting for the producer when empty in between". The first version popped a fixed kTotal times and asserted non-NULL, going red on
     * "pop returned NULL" -- which is the queue's correct behavior; the test was wrong. */
    std::set<std::string> seen;
    int got = 0;
    int idle_spins = 0;
    while (got < kTotal) {
        qz_msg_t *m = qz_out_pop(rt);
        if (m) {
            seen.insert(std::string(m->data, m->len));
            got++;
            idle_spins = 0;
            continue;
        }
        if (producers_done.load(std::memory_order_acquire) &&
            pushed.load(std::memory_order_acquire) >= kTotal) {
            break;                       /* all producers done, the count is full, yet pop is empty -> really lost */
        }
        if (++idle_spins > 200000) break; /* fallback, do not let the failure path spin forever */
        std::this_thread::yield();
    }
    for (auto &p : producers) p.join();
    producers_done.store(true, std::memory_order_release);

    EXPECT_EQ(kThreads * kPer, got) << "popped total does not match pushed total";
    EXPECT_EQ((size_t)(kThreads * kPer), seen.size()) << "duplicate content (the same frame delivered twice)";
    EXPECT_EQ(nullptr, qz_out_pop(rt)) << "nothing should remain after taking everything";

    qz_destroy(rt);
}
