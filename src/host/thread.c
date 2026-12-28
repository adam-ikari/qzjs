/*
 * qzjs Thread Main Loop (execution model A)
 *
 * qz_t owns an internal thread: uv_loop_init + wake async registration, the JS
 * runtime is built by qz_runtime_init (polyfill injection / extension init / DAP
 * attach), then it shakes hands with the host via mutex+cond (qz_create blocks
 * until thread_ready). Afterwards the thread processes events in
 * uv_run(UV_RUN_ONCE) (the wake callback drains the inbound FIFO and dispatches
 * onmessage), flushing microtasks between events. destroy sets shutting_down and
 * wakes it -> the thread leaves the main loop -> qz_thread_teardown cleans up.
 *
 * The PAL-era deferred queue ("callbacks queue on the thread, qz_tick replays") is
 * gone: all libuv callbacks (timer/io/wake) already run on the qzjs thread, so
 * JS_Call directly.
 */

#include "base/qz_rt.h"
#include <stdlib.h>
#include <string.h>

/* ── idle detection (qz_wait_idle support) ── */

/* uv_walk callback: any active handle other than the internal wake async → busy */
typedef struct {
    qz_t *rt;
    int busy;
} qz_idle_state_t;

static void qz_idle_walk_cb(uv_handle_t *h, void *arg)
{
    qz_idle_state_t *st = (qz_idle_state_t *)arg;
    if (h == (uv_handle_t *)&st->rt->wake) return;   /* exclude the internal wake async */
    /* CTL-2 §2.3: the local control endpoint (listener + live connections) is an
     * infrastructure handle and does not take part in idle detection -- otherwise a
     * runtime with an endpoint open (especially while qzjs-ctl is connected) is never
     * idle, and wait_idle/destroy hang. Same exemption as wake async / IPC pipe / DAP timer. */
    if (qz_ctl_endpoint_owns(st->rt, h)) return;
    /* M-P1 + layered spawn: the IPC pipe of a JS-managed process worker is always
     * active (the duplex channel stays open for the child s lifetime) -- wait_idle must
     * exempt it, otherwise a host script never exits idle while a process worker is alive.
     * Mirrors the DAP timer exemption. */
#ifndef QZ_USE_MOCK_LIBUV
    if (qz_proc_handle_is_pipe(st->rt, h)) return;
#endif
#ifdef QZ_DEBUG_SUPPORT
    /* The periodic DAP poll timer attached by the debugger does not count as "busy" --
     * wait_idle should exit normally, not be forever judged busy because of it (a
     * constantly active 50ms timer). */
    if (st->rt->dap_timer_active && h == (uv_handle_t *)&st->rt->dap_timer)
        return;
#endif
    if (!uv_is_closing(h) && uv_is_active(h)) st->busy = 1;
}

/* no active handle besides wake async and an empty message queue → idle。
 * Not static: the M-P2 main RT process (rt_main.c serve form) reuses the same
 * idle detection. */
int qz_loop_idle(qz_t *rt)
{
    if (qz_msg_has_pending(rt)) return 0;   /* inbound queue non-empty */
    /* Drain JS microtasks/pending jobs first: a promise callback may have queued a job
     * in the previous event round, and running a job can itself queue new ones
     * (.then chains). If jobs remain after the flush (JS_IsJobPending), it must be
     * judged busy -- otherwise wait_idle tears down early and promise callbacks
     * (the JS_Call resolve in bridge_io_done, ...) touch a freed JSRuntime
     * -> UAF / lost callbacks. */
    qz_tick(rt);
    if (JS_IsJobPending(rt->jsrt)) return 0;
    qz_idle_state_t st;
    st.rt = rt;
    st.busy = 0;
    uv_walk(&rt->loop, qz_idle_walk_cb, &st);
    if (st.busy) return 0;
    /* fs/http requests are not handles, so uv_walk cannot see them. If thread-pool work
     * is in flight or its completion callback (work_done) is still queued on the loop,
     * idle detection must count it as "busy", otherwise wait_idle tears down before
     * work_done is processed and its callback (bridge_io_done) touches a freed
     * JSRuntime -> UAF. */
    if (rt->loop.active_reqs.count != 0) return 0;

    /* Each worker has its **own uv_loop** (uv_loop_init(&w->self->loop) in worker.c),
     * and the checks above only look at this rt s loop -- a parent being idle says
     * nothing about a worker being idle. fetch/timers started inside a worker hang
     * off the worker s own loop, invisible to the parent, so wait_idle tears down
     * early and the worker s async results are silently dropped
     * (symptom: with only fetch in a worker script, the parent receives nothing).
     *
     * Only an **atomic read** is done here: the busy bit is computed and published
     * by the worker on its own thread (see qz_worker_thread_main). Never walk a
     * worker s loop or call its JS from another thread -- that is exclusive
     * ownership of the worker thread.
     *
     * A shutting_down worker is no longer waited for: it is exiting, waiting is
     * pointless, and its thread is about to end and clear busy itself, but the
     * parent should not block in the meantime. */
    for (int i = 0; i < QZ_MAX_WORKERS; i++) {
        qz_worker_t *w = rt->workers[i];
        if (!w) continue;
        if (__atomic_load_n(&w->shutting_down, __ATOMIC_ACQUIRE)) continue;
        if (__atomic_load_n(&w->busy, __ATOMIC_ACQUIRE)) return 0;
    }
    return 1;
}

/* uv_async callback: runs on the qzjs thread; drains the inbound queue and dispatches onmessage */
static void qz_wake_cb(uv_async_t *a)
{
    qz_t *rt = (qz_t *)a->data;
    if (__atomic_load_n(&rt->shutting_down, __ATOMIC_ACQUIRE)) return;
    qz_msg_t *m;
    while ((m = qz_msg_pop(rt)) != NULL) {
        /* CTL-0 §1.2: CONTROL commands go to control_dispatch (WAKE_SAFEPOINT ones run
         * in place); the rest (including M-P3 PORT_TRANSFER) go through
         * __qz_dispatch__, with kind passed to JS as the third argument. Note this is
         * an equality test, not a truthiness test: flags now have nonzero values
         * other than CONTROL. */
        if (m->flags == QZ_MSG_FLAG_CONTROL)
            qz_control_dispatch(rt, m);
        else if (m->flags == QZ_MSG_FLAG_GC_RUN) {
            /* Like rt_main child_wake_cb: reclaim reference cycles in place with
             * mark-sweep at the C layer, without entering JS (no JS stack needed); this
             * point is a definite WAKE_SAFEPOINT. Goes through the single entry
             * qz_gc_drive: reclaim + count (constraints 3, 5). */
            qz_gc_drive(rt);
        } else
            qz_dispatch_message(rt, m);
        /* The node is not freed: pop already freed the old head; m becomes the next head */

        /* Drain microtasks right after each message dispatch: a host often posts the
         * next message from inside the message callback (the JS onmessage inlined by
         * dispatch); if flushing were deferred until uv_run returns, the next message s
         * JS would be dispatched before this message s promise side effects settle
         * (reading stale state). Per-message flushing preserves the event-loop
         * semantics "each message = one task, microtasks run after the task". */
        qz_tick(rt);
    }
}

void qz_thread_main(void *arg)
{
    qz_t *rt = (qz_t *)arg;
    int loop_inited = 0;
    rt->debug = rt->config.debug;

    if (uv_loop_init(&rt->loop) != 0) {        rt->ready_err = -1;
    } else {
        loop_inited = 1;
        rt->wake.data = rt;
        if (uv_async_init(&rt->loop, &rt->wake, qz_wake_cb) != 0) {            rt->ready_err = -1;
        } else if (rt->config.control_plane == QZ_CONTROL_LOCAL &&
                   qz_ctl_endpoint_init(rt) != 0) {
            /* LOCAL-mode endpoint bind/listen failed -> fail explicitly (never silently
             * downgrade to IN_PROC; same as §5.3: a missing capability is an error,
             * not something to fake). */
            rt->ready_err = -1;
        } else if (qz_runtime_init(rt) != 0) {            rt->ready_err = -1;
        } else if (rt->config.initial_script) {
            char *err = NULL;
            if (qz_eval_internal(rt, rt->config.initial_script, &err) != 0) {
                /* Error: record ready_err, the thread exits after the handshake; qz_create returns NULL */
                free(err);
                rt->ready_err = -1;
            }
        }
        /* Bytecode is evaluated after the script (initial_bytecode stacks on top, see
         * qzjs.h): the script can install bootstrap/globals, then the precompiled main
         * program runs. */
        if (rt->ready_err == 0 && rt->config.initial_bytecode &&
            rt->config.initial_bytecode_len) {
            char *err = NULL;
            int rc = qz_eval_bytecode_internal(rt, rt->config.initial_bytecode,
                                               rt->config.initial_bytecode_len,
                                               &err);
            if (rc != 0) {
                free(err);
                rt->ready_err = -1;
            }
        }
    }

    /* ready handshake: atomic store (host qz_create spins until it reads 1).
     * No mutex/cond: on PVE 6.17 kernels pthread_cond wakeups fail after an
     * fd is created. */
    __atomic_store_n(&rt->thread_ready, 1, __ATOMIC_RELEASE);

    if (rt->ready_err) {
        /* init failed: clean up, then the thread exits on its own */
        if (loop_inited) qz_thread_teardown(rt);
        return;
    }
    /* ==== Main loop ==== */
    while (!__atomic_load_n(&rt->shutting_down, __ATOMIC_ACQUIRE)) {
        uv_run(&rt->loop, UV_RUN_ONCE);  /* block for events; messages are dispatched during wake_cb */
        /* CTL-0 §1.2: each round also scans expired receipt entries and sends TIMEOUT receipts. */
        qz_ctl_reap_timeouts(rt);
        if (__atomic_load_n(&rt->shutting_down, __ATOMIC_ACQUIRE)) break;
        qz_tick(rt);
        if (__atomic_load_n(&rt->wait_idle, __ATOMIC_ACQUIRE) && qz_loop_idle(rt)) {
            __atomic_store_n(&rt->shutting_down, 1, __ATOMIC_RELEASE);
            break;
        }
    }
    qz_thread_teardown(rt);
}
