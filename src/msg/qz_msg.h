/* Message queue (msgq) types + in-process FIFO/mailbox API.
 * qz_msg_t/qz_mq_t are embedded by reference in qz_t, so the msg layer is a
 * downstream dependency of qz_core.h. */
#ifndef QZ_MSG_H
#define QZ_MSG_H

/* Message queue = host IPC (uv__queue node + mailbox + eventfd wakeup). The
 * in-module guest kernel has no host message channel → this whole file is not
 * compiled under QZ_VM_GUEST. */
#ifndef QZ_VM_GUEST

#include "base/qz_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Inbound message source: 0 = host; >0 = worker id (Task 4). */
typedef enum { QZ_MSG_SRC_HOST = 0 } qz_msg_src_t;

/* Inbound message FIFO flags — the queue-side projection of the envelope
 * `kind` (ipc_envelope.h §4.1). CONTROL is intercepted at the wake split point
 * (control_dispatch); PORT_TRANSFER still takes the application path but JS
 * receives kind as __qz_dispatch__'s third argument, so the port layer routes
 * by the PORT_TRANSFER header instead of guessing the payload shape (M-P3). */
#define QZ_MSG_FLAG_CONTROL       1   /* kind=CONTROL(3) */
#define QZ_MSG_FLAG_PORT_TRANSFER 2   /* kind=PORT_TRANSFER(1) */
/* Explicit GC drive (qz_gc()): NOT a CONTROL kind — CONTROL is gated by the
 * control_plane setting (dropped when OFF, §4.1), whereas GC drive is the
 * host's memory management and is orthogonal to "should the control plane be
 * exposed": qz_gc() must still take effect at OFF. Its cross-process form is
 * the envelope CONTROL-kind system message {"qzjs":1,"gc":1} (see
 * ipc_process.h); once it reaches the main-RT it becomes this flag enqueued
 * into msgq, where the wake split point runs JS_RunGC in place, without
 * entering JS or sending a receipt. */
#define QZ_MSG_FLAG_GC_RUN        4

/* flags -> envelope kind for the JS dispatch boundary (control never reaches
 * __qz_dispatch__: the wake split point consumes it). */
static inline int qz_msg_kind(uint8_t flags)
{
    return flags == QZ_MSG_FLAG_PORT_TRANSFER ? 1 /* IPC_ENV_KIND_PORT_TRANSFER */
                                                : 0 /* IPC_ENV_KIND_MESSAGE */;
}

/* Inbound message FIFO node. The queue is lock-free MPSC built on libuv's
 * uv__queue (single-linked via q.next; see msgq.c). data points into the
 * same allocation (char array after the struct header). */
typedef struct qz_msg_s {
    struct uv__queue q;   /* libuv intrusive queue node (q.next = lock-free link) */
    char *data;
    size_t len;
    int source;
    uint8_t flags;        /* QZ_MSG_FLAG_* */
    /* Outbound metadata (C-layer provenance; never set from JS). */
    uint8_t origin;       /* qz_message_source_t */
    uint8_t context;      /* qz_message_context_t */
    int worker_id;
} qz_msg_t;

/* Lock-free MPSC container (msgq.c algorithm reused verbatim): tail is
 * exchanged ACQ_REL by producers, head is always owned by the consumer, stub
 * is the resident sentinel. The inbound queue keeps rt's historical loose
 * fields (msg_head/msg_tail/msg_stub); this container is used for the
 * outbound mailbox. */
typedef struct qz_mq_s {
    qz_msg_t *head;
    qz_msg_t *tail;
    qz_msg_t stub;
} qz_mq_t;

/* msgq.c — thread-safe inbound FIFO + outbound mailbox (same MPSC algorithm, two instances) */
int qz_msg_push(qz_t *rt, const char *data, size_t len, int source, int flags);
qz_msg_t *qz_msg_pop(qz_t *rt);
int qz_msg_has_pending(qz_t *rt);   /* check the queue is non-empty on the consumer thread (lock-free read) */
void qz_msg_free(qz_msg_t *m);

void qz_out_mq_init(qz_t *rt);                  /* initialize the mailbox at create time */
int  qz_out_push(qz_t *rt, const char *json, size_t len); /* enqueue + eventfd write */
int  qz_out_push_ex(qz_t *rt, const char *json, size_t len,
                    int origin, int context, int worker_id);
/* Test hook: force the main allocation of the next N qz_out_push calls to fail
 * (N=0 disables), used to directly verify "on OOM the host sees the marker
 * frame in the stream". Always 0 in production, so the branch never taken.
 * per-rt scope — deliberately not env/global: that would leave a master switch
 * for silent message drops in the production library, and several rt's in one
 * process would share the budget. See the shape rationale in src/msg/msgq.c.
 * Test case: test/test_mailbox_oom_gtest.cpp. */
void qz_test_mailbox_fault(qz_t *rt, int n);
qz_msg_t *qz_out_pop(qz_t *rt);                 /* host recv thread (single consumer) */
int  qz_out_has_pending(qz_t *rt);
void qz_post_to_host(qz_t *rt, const char *json, size_t len); /* the single outbound funnel */
void qz_post_to_host_ex(qz_t *rt, const char *json, size_t len,
                        int origin, int context, int worker_id);
void qz_mailbox_teardown(qz_t *rt); /* drain the mailbox + close out_efd (idempotent; qzjs.c, called after join) */

#ifdef __cplusplus
}
#endif

#endif /* !QZ_VM_GUEST */

#endif /* QZ_MSG_H */
