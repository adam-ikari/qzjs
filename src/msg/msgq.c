/*
 * qzjs Message Queues — lock-free MPSC on libuv primitives
 *
 * Philosophy: every qzjs runtime/worker is single-threaded; no mutex/cond
 * inside the core (on some kernels futex/pthread_cond wakeups are unreliable,
 * e.g. PVE 6.17 after an fd is created). Cross-thread communication uses only
 * libuv (uv_async_send) for loop-owned wakeups, or a plain eventfd + the
 * mailbox consume protocol for host-side wakeups — never futex/condvar.
 * GCC/Clang atomics carry the memory ordering:
 *
 *   - push (any producer thread): write the node, atomically exchange
 *     tail to claim a unique predecessor, then release-store the link
 *     into the predecessor's q.next. Each producer gets a distinct
 *     predecessor, so there is no write-write race.
 *   - pop / has_pending (the exclusive consumer, per queue): acquire-load
 *     head->q.next. The consumer owns head, so no lock is needed.
 *
 * Ordering: the ACQ_REL exchange pairs with the acquire load of q.next, making
 * the node contents written before the exchange visible to the consumer; FIFO
 * order follows the linked q.next chain.
 *
 * Two instances per runtime:
 *   - inbound  (rt->msg_head/msg_tail/msg_stub): many producers (host API,
 *     workers, control plane) → the qzjs/main-RT thread consumes. Push does
 *     NOT wake the loop; each inbound call site sends uv_async explicitly
 *     (wakeup is decoupled from the container: pushing into the mailbox
 *     direction must never wake the library thread, and conversely each
 *     inbound call site decides for itself when a wakeup is needed).
 *   - outbound mailbox (rt->mq_out): the library's host-side and JS threads
 *     produce, the host consumes via qz_recv_message (single-consumer rule,
 *     see qzjs.h). Push writes the eventfd AFTER linking
 *     (publish-before-signal: immune to lost wakeups as long as the host
 *     follows the three-step consume protocol).
 */

#include "base/qz_rt.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>

/* Generic MPSC: `tail` is exchanged by producers (ACQ_REL), `head` is owned by
 * the exclusive consumer, `stub` is the resident sentinel (after init
 * head == tail == &stub). Pop frees the OLD head only — the returned node is
 * dispatched by the caller and becomes the next pop's head; head never dangles.
 * Used by the outbound mailbox (rt->mq_out); the inbound queue keeps its
 * long-standing inline fields (msg_head/msg_tail/msg_stub). */

/* ── inbound (existing field names kept: rt->msg_head/msg_tail/msg_stub) ── */

int qz_msg_push(qz_t *rt, const char *data, size_t len, int source, int flags)
{
    /* len+1 plus sizeof(qz_msg_t) must not overflow, otherwise malloc gets a
     * small block and memcpy writes out of bounds. len comes from a JS-side
     * ArrayBuffer length or the host, so it can theoretically reach SIZE_MAX
     * (integer overflow) or a huge value (allocation bomb); reject both here. */
    if (len > (size_t)-1 - sizeof(qz_msg_t) - 1) return -1;
    qz_msg_t *m = (qz_msg_t *)malloc(sizeof *m + len + 1);
    if (!m) return -1;   /* OOM: refuse to enqueue instead of dereferencing NULL */
    m->data = (char *)(m + 1);
    memcpy(m->data, data, len);
    m->data[len] = '\0';
    m->len = len;
    m->source = source;
    m->flags = (uint8_t)flags;
    m->origin = 0;
    m->context = 0;
    m->worker_id = 0;

    /* Publish the node, then link it after the previous tail (ACQ_REL so the
     * consumer's acquire sees all fields written before the exchange).
     * The wakeup is not here: each inbound call site does
     * uv_async_send(&rt->wake) itself. */
    __atomic_store_n(&m->q.next, (struct uv__queue *)NULL, __ATOMIC_RELAXED);
    qz_msg_t *prev = __atomic_exchange_n(&rt->msg_tail, m, __ATOMIC_ACQ_REL);
    __atomic_store_n(&prev->q.next, &m->q, __ATOMIC_RELEASE);
    return 0;
}

qz_msg_t *qz_msg_pop(qz_t *rt)
{
    qz_msg_t *head = rt->msg_head;
    struct uv__queue *nq = __atomic_load_n(&head->q.next, __ATOMIC_ACQUIRE);
    if (nq == NULL) return NULL;
    qz_msg_t *next = uv__queue_data(nq, qz_msg_t, q);
    rt->msg_head = next;
    if (head != &rt->msg_stub) free(head);
    return next;
}

int qz_msg_has_pending(qz_t *rt)
{
    /* Consumer-thread check; head does not migrate across threads, safe
     * without a lock. */
    return __atomic_load_n(&rt->msg_head->q.next, __ATOMIC_ACQUIRE) != NULL;
}

void qz_msg_free(qz_msg_t *m)
{
    free(m);
}

/* ── outbound mailbox ──
 * payload semantics are byte-for-byte isomorphic to inbound: len+1 copy,
 * NUL-terminated, freed by the host. */

void qz_out_mq_init(qz_t *rt)
{
    rt->mq_out.head = rt->mq_out.tail = &rt->mq_out.stub;
    __atomic_store_n(&rt->mq_out.stub.q.next, (struct uv__queue *)NULL,
                     __ATOMIC_RELAXED);
}

/* Link an already-filled node and send the wakeup. publish-before-signal: link
 * first, then bump the counter, which together with the host's three-step
 * consume protocol (drain the mailbox, then clear the fd, then re-check)
 * guarantees no lost wakeup. A failed efd write (practically impossible
 * outside EMFILE) does not affect the message itself — recv polling still
 * finds it. */
static void qz_out_link(qz_t *rt, qz_msg_t *m)
{
    __atomic_store_n(&m->q.next, (struct uv__queue *)NULL, __ATOMIC_RELAXED);
    qz_msg_t *prev = __atomic_exchange_n(&rt->mq_out.tail, m, __ATOMIC_ACQ_REL);
    __atomic_store_n(&prev->q.next, &m->q, __ATOMIC_RELEASE);

    if (rt->out_efd >= 0) {
        uint64_t one = 1;
        ssize_t rc = write(rt->out_efd, &one, sizeof one);
        (void)rc;
    }
}

/* Marker frame for allocation failure. The outbound mailbox is unbounded (it
 * keeps growing until the host drains it, up to malloc failure), so this path
 * must exist; but it must NOT be silent — a silent drop leaves an unmarked
 * hole in the stream the host sees: the host neither knows a message is
 * missing, nor which one, nor has any way to fetch it.
 * First try to stuff in a fixed-size error frame to mark the hole (OOM is
 * often transient/fragmented, so a small allocation may still succeed and the
 * marker gets into the mailbox); only when even that cannot be allocated does
 * it fall back to stderr, throttled by cumulative count (1,2,4,8,…) so an OOM
 * storm does not overwhelm stderr itself. */
static void qz_out_report_oom(qz_t *rt)
{
    static const char kOom[] =
        "{\"type\":\"error\",\"error\":\"mailbox-alloc-failed\","
        "\"hint\":\"outbound mailbox is unbounded; drain it faster — "
        "this frame marks a dropped message\"}";
    /* No throttling: every failure gets a marker. I considered throttling so
     * each failure does not hang yet another node and make OOM worse — but
     * that amounts to allowing "the first drop has no marker", which directly
     * violates the invariant this function guards (the host must see the hole
     * in the stream). And under real OOM this ~183B node (sizeof(qz_msg_t)
     * 40 + marker frame 143) also fails to allocate, falling through to the
     * throttled stderr below — the self-limit comes from the fact of malloc
     * failure, not from a gate we add ourselves. */
    qz_msg_t *m = (qz_msg_t *)malloc(sizeof *m + sizeof kOom);
    if (!m) {
        static int64_t reported;
        int64_t n = __atomic_add_fetch(&reported, 1, __ATOMIC_RELAXED);
        if (n == 1 || (n & (n - 1)) == 0)
            fprintf(stderr,
                    "qzjs: mailbox alloc failed, message dropped (%lld so far) "
                    "— even the marker frame could not be allocated\n",
                    (long long)n);
        return;
    }
    m->data = (char *)(m + 1);
    memcpy(m->data, kOom, sizeof kOom - 1);
    m->len = sizeof kOom - 1;
    m->source = 0;
    m->flags = 0;
    qz_out_link(rt, m);
}

/* Test-only hook: force the MAIN allocation of the next N qz_out_push calls on
 * rt to fail (N=0 disables). Used to directly verify the invariant "on OOM the
 * host sees the marker frame in the stream" — actually exhausting machine
 * memory is not a reproducible test technique. The marker frame's own
 * allocation is unaffected, so the marker always reaches the mailbox (unless
 * even that cannot be allocated, which is exactly the second path to verify).
 * rt is allocated with calloc, so the default 0 means no injection.
 * Usage: see test/test_mailbox_oom_gtest.cpp.
 *
 * Shape rationale: this is a per-rt field with NO env entry point. It was once
 * a process-wide global plus the environment variable
 * QZ_MAILBOX_FAULT_INJECT, at the cost of:
 *   · leaving a master switch for "silently drop messages" in the production
 *     library — anyone who leaves a line in their shell profile or a CI-global
 *     env starts silently dropping messages at runtime, with no symptom in the
 *     logs, and nobody could trace the symptom back to that variable;
 *   · a process-wide scope means several rt's in one process share the budget,
 *     which is not at all what "inject N outbound allocation failures" means;
 *   · needing an init latch as well, since a global cannot be re-armed — while
 *     adding the N=3 case it turned out a test process could only inject once.
 * The correct scope is per-rt: one int field is enough, and all three problems
 * vanish. */
void qz_test_mailbox_fault(qz_t *rt, int n)
{
    __atomic_store_n(&rt->out_fault, n > 0 ? n : 0, __ATOMIC_RELAXED);
}

int qz_out_push_ex(qz_t *rt, const char *json, size_t len,
                   int origin, int context, int worker_id)
{
    if (len > (size_t)-1 - sizeof(qz_msg_t) - 1) return -1;
    /* On an injection hit, take the OOM marker path (rt->out_fault is set by
     * qz_test_mailbox_fault and is always 0 in production, so this is just one
     * load plus one branch; push already does malloc + an atomic link, so the
     * overhead is negligible). Saturating decrement: once it reaches 0 it
     * stops decreasing, so the counter can never go negative and be misread
     * as something else. */
    int prev = __atomic_load_n(&rt->out_fault, __ATOMIC_RELAXED);
    int inject = 0;
    for (;;) {
        if (prev <= 0) break;
        if (__atomic_compare_exchange_n(&rt->out_fault, &prev, prev - 1, 0,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            inject = 1;
            break;
        }
    }
    qz_msg_t *m = inject ? NULL : (qz_msg_t *)malloc(sizeof *m + len + 1);
    if (!m) {
        qz_out_report_oom(rt);
        return -1;
    }
    m->data = (char *)(m + 1);
    memcpy(m->data, json, len);
    m->data[len] = '\0';
    m->len = len;
    m->source = 0;
    m->flags = 0;
    m->origin = (uint8_t)origin;
    m->context = (uint8_t)context;
    m->worker_id = worker_id;
    qz_out_link(rt, m);
    return 0;
}

int qz_out_push(qz_t *rt, const char *json, size_t len)
{
    return qz_out_push_ex(rt, json, len, 0 /* runtime */, 0 /* main */, 0);
}

qz_msg_t *qz_out_pop(qz_t *rt)
{
    qz_msg_t *head = rt->mq_out.head;
    struct uv__queue *nq = __atomic_load_n(&head->q.next, __ATOMIC_ACQUIRE);
    if (nq == NULL) return NULL;
    qz_msg_t *next = uv__queue_data(nq, qz_msg_t, q);
    rt->mq_out.head = next;
    if (head != &rt->mq_out.stub) free(head);
    return next;
}

int qz_out_has_pending(qz_t *rt)
{
    return __atomic_load_n(&rt->mq_out.head->q.next, __ATOMIC_ACQUIRE) != NULL;
}

/* The single outbound funnel. Three-way split:
 *   - main-RT subprocess (rt->host_emit = server_emit_cb, installed inside
 *     rt_main.c) → via the process uplink channel, byte-for-byte identical to
 *     the old public-callback era;
 *   - a worker's own rt → dropped (a worker's messages only go to the parent
 *     endpoint, and the parent endpoint forwards them);
 *   - host rt (same mailbox for both compilation models) → qz_out_push,
 *     waiting for the host's qz_recv_message.
 * The library never calls host code directly: host_emit is the library's own
 * internal hook (inside the subprocess). */
void qz_post_to_host_ex(qz_t *rt, const char *json, size_t len,
                        int origin, int context, int worker_id)
{
    if (rt->host_emit) { rt->host_emit(rt, json, len, origin, context, worker_id); return; }
    if (rt->worker_self) return;   /* a worker has no host visibility */
    qz_out_push_ex(rt, json, len, origin, context, worker_id);
}

void qz_post_to_host(qz_t *rt, const char *json, size_t len)
{
    qz_post_to_host_ex(rt, json, len, 0 /* runtime */, 0 /* main */, 0);
}
