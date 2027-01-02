/*
 * qzjs Host-side main-RT channel backend (M-P7, QZ_PROCESS_MODEL=ISOLATED)
 *
 * Host-process side: qz_create spawns the main RT process (qzjs-rt --qzjs-rt-server)
 * internally, completes the M-P1 handshake + synchronous raw-fd read of
 * CONTROL{ready}, then starts **the library-owned host-side thread** running
 * rt->loop. From then on there is exactly one uv_pipe channel (socketpair) between
 * the host and the main RT, and only a set of inbound APIs + one FIFO mailbox
 * between the host and the library -- qzjs never calls host code:
 *
 *   qz_post_message  -> host inbound FIFO (MPSC, pushed by host threads) -> host-side thread wraps in envelope and writes the channel
 *   channel read callback decodes envelope -> outbound message goes into the rt->mq_out mailbox -> host fetches it with qz_recv_message
 *   qz_wait_idle     -> send CONTROL{idle} -> main RT drains, acks and exits itself -> join the host-side thread
 *   qz_destroy       -> ask the host-side thread to shut the main RT down (§9.2 three-stage termination, <=2s freeze on the host-side thread) -> join -> free
 *
 * Threading model (M-P7 decision of record, reversing M-P6 s cfg.uv_loop injection
 * contract): the library fully owns threads and loops -- host-side handles (pipe
 * read callback, tx spill timer, wake async) hang off the library s rt->loop,
 * driven exclusively by the library s host-side thread; blocking APIs never touch
 * the loop: ping polls an atomic flag filled in by the caller thread with backoff,
 * wait_idle/destroy just join (completion events, no polling). When the main RT
 * hangs, the wall-clock freeze of three-stage termination falls on the
 * **host-side thread** (I5 clause 2: the calling thread only waits for a join), so
 * the host event system is unaffected. Mailbox writes use MPSC + eventfd
 * (msgq.c), with no contention against the host-side thread.
 *
 * Design: docs/plans/2026-09-04-multi-process-model.md §3.3, §6, §9.2, M-P2/M-P7.
 */

#include "base/qz_rt.h"
#include "ipc/ipc_process.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>
#include <errno.h>
#include <time.h>    /* nanosleep: backoff for ping waits */
#include <cJSON.h>

/* -- Cross-layer liveness ping/pong (host -> any worker in the tree, §8.2 path addressing) --
 *
 * payload format (PING): {"qzjs":1,"ping":N,"tp":[...]} -- "tp" is the root-relative
 * slot chain (the same §8.2 scheme as target_path on the command side); PONG echoes
 * "tp" as a transit marker: an intermediate node s read callback sees tp and forwards
 * it up the parent channel (keeping corr) without consuming it in its own
 * ping_seq/pong_seq pairing slots; a failed forward replies
 * {"qzjs":1,"pfail":1,"corr":N} so the host gets -1 fast. */

/* Waiting for a ping has neither a wakeup fd nor a completion event (PONG/pfail are
 * filled in by the read callback on the library s host-side thread), so it can only
 * poll -- and must back off: a sched_yield busy-wait would burn a whole core for the
 * timeout window. Start at 100us and double up to a 1ms cap (receipt latency <=1ms,
 * near-zero CPU). No cond/futex (PVE 6.17 kernel bug); nanosleep just wakes itself
 * on a timer. */
static void qz_ping_backoff(int *step_us)
{
    struct timespec ts = { .tv_sec = 0, .tv_nsec = (long)*step_us * 1000L };
    nanosleep(&ts, NULL);
    /* The doubling must happen **before the cap check**, but with one step of
     * headroom: with `< 1000` the sequence is 100->200->400->800->1600 and sticks at
     * 1600, i.e. an effective cap of 1.6ms, contradicting the 1ms in the comment
     * above. With `<= 500` the sequence is 100->200->400->**800** and settles at 800
     * (not 1000: doubling only happens at <=500, and 800 is already past that). 800us
     * still fits under the "receipt latency <=1ms" bound above; the cap is just one
     * notch below 1ms. */
    if (*step_us <= 500) *step_us *= 2;
}

int qz_ping_path(qz_t *rt, const int32_t *path, int path_len,
                   int32_t timeout_ms)
{
    if (!rt || rt->magic != QZ_MAGIC || !path || path_len <= 0 ||
        path_len > QZ_SELF_PATH_MAX)
        return -1;
    if (!rt->proc || rt->proc->state != QZ_PROC_RUN) return -1;
    if (__atomic_load_n(&rt->shutting_down, __ATOMIC_ACQUIRE)) return -1;

    /* Build the PING payload: {"qzjs":1,"ping":seq,"tp":[p0,p1,...]}. corr reuses the
     * slot already defined in §4.1 (same as qz_ping); tp is a payload extension field,
     * so the envelope schema is unchanged. tp[0] is the envelope target (the direct
     * child slot of the root, same as N-P3). */
    int32_t seq = __atomic_add_fetch(&rt->ping_seq, 1, __ATOMIC_ACQ_REL);
    /* Budget: prefix ~27B + 8 slots x 6B (worst-case u16 is 5 digits + comma) + 2B tail
     * ~= 77B; with 64 a legal deep path would be wrongly rejected as -1 by the
     * snprintf guard. */
    char msg[128];
    int off = snprintf(msg, sizeof msg, "{\"qzjs\":1,\"ping\":%d,\"tp\":[",
                       seq);
    if (off < 0 || off >= (int)sizeof msg) return -1;
    for (int i = 0; i < path_len; i++) {
        int n = snprintf(msg + off, (size_t)((int)sizeof msg - off),
                         "%s%d", i ? "," : "", path[i]);
        if (n < 0 || off + n >= (int)sizeof msg) return -1;
        off += n;
    }
    if (off + 2 >= (int)sizeof msg) return -1;
    msg[off++] = ']';
    msg[off++] = '}';
    msg[off] = '\0';

    if (qz_proc_post(rt->proc, QZ_IPC_HOST_ID, path[0],
                       IPC_ENV_KIND_CONTROL, seq,
                       (const uint8_t *)msg, (uint32_t)off) < 0)
        return -1;

    int64_t deadline = qz_now_ms() + timeout_ms;
    int step_us = 100;
    for (;;) {
        if (__atomic_load_n(&rt->pong_seq, __ATOMIC_ACQUIRE) >= seq)
            return 0;   /* PONG within the deadline = target loop is responsive */
        if (__atomic_load_n(&rt->ping_fail, __ATOMIC_ACQUIRE) >= seq)
            return -1;  /* pfail: forward failed / path missing / channel dead */
        if (qz_now_ms() >= deadline) return 1;   /* timeout = target loop blocked */
        if (__atomic_load_n(&rt->shutting_down, __ATOMIC_ACQUIRE)) return -1;
        /* PONG/pfail are filled in by the read callback on the library s host-side
         * thread; the calling thread polls with backoff (M-P7: does not drive the loop). */
        qz_ping_backoff(&step_us);
    }
}



/* -- Inbound dispatch (host-side thread, inside the read callback) --
 * Decoded envelope -> host semantics (everything goes to the mailbox; the library
 * never calls host functions):
 *   payload == NULL -> main RT exited/died (EOF, proc already reaped);
 *   kind == MESSAGE -> mailbox;
 *   kind == CONTROL -> M-P2 protocol (idle ack / pong / pfail) consumed in place;
 *   other CONTROL (control-plane receipts, ...) also go to the mailbox, matching
 *   the thread backend.
 * READY is not handled here: it is consumed synchronously by qz_proc_wait_ready_raw
 *   during create; pre-ready frames are replayed into the mailbox by start_read_cb
 *   (in place before qz_create returns). */
static void host_proc_msg_cb(void *user, int8_t kind, int32_t source,
                             int32_t corr,
                             const uint8_t *payload, uint32_t len)
{
    qz_t *rt = (qz_t *)user;
    QZ_UNUSED(source);
    QZ_UNUSED(corr);

    if (!payload) {
        /* Main RT exited: the host-side thread winds down (DEAD detection/flag), and
         * the join in wait_idle/destroy returns accordingly. Dying before ready ->
         * ready_err (qz_create fails explicitly, no silent downgrade, §5.3).
         * M-P4 §9.3 crash detection: already ready and an unexpected exit (neither
         * an idle self-exit ack nor a host-initiated shutdown) -> an error frame goes
         * to the mailbox, which the host gets with its first recv after wait_idle.
         * Ordering (G): push to mailbox first, set shutting_down after -- when the
         * join in wait_idle returns the frame is necessarily in the mailbox (join
         * synchronizes with the host-side thread s termination, all its writes visible). */
        int was_ready = __atomic_load_n(&rt->thread_ready, __ATOMIC_ACQUIRE);
        int expected = __atomic_load_n(&rt->idle_ack, __ATOMIC_ACQUIRE) ||
                       __atomic_load_n(&rt->shutting_down, __ATOMIC_ACQUIRE);
        if (!was_ready) {
            rt->ready_err = -1;
            __atomic_store_n(&rt->thread_ready, 1, __ATOMIC_RELEASE);
        }
        if (was_ready && !expected) {
            static const char *kExitErr =
                "{\"type\":\"error\",\"error\":\"main-runtime-process-exited-unexpectedly\"}";
            qz_out_push_ex(rt, kExitErr, strlen(kExitErr),
                           QZ_MESSAGE_SOURCE_CRASH, QZ_MESSAGE_CONTEXT_MAIN, 0);
        }
        __atomic_store_n(&rt->shutting_down, 1, __ATOMIC_RELEASE);
        return;
    }

    if (kind == IPC_ENV_KIND_CONTROL) {
        int val = 0;
        qz_ipc_ctl_kind_t k = qz_ipc_ctl_classify(payload, len, &val);
        if (k == QZ_IPC_CTL_IDLE && val == 1) {
            __atomic_store_n(&rt->idle_ack, 1, __ATOMIC_RELEASE);
            return;
        }
        if (k == QZ_IPC_CTL_PONG) {
            /* Liveness reply direct from the C read callback / relayed through the tree:
             * the cross-layer form (with tp) fills pong_seq for qz_ping_path to pair
             * against -- the single-hop qz_ping seq and the cross-layer seq share one
             * monotonic source, and both APIs test "pong_seq >= seq", so no second
             * slot is needed. A PONG without tp cannot be a transit frame (tp is only
             * sent by qz_ping_path), so the semantics are unchanged. PONG never goes
             * to the mailbox. */
            __atomic_store_n(&rt->pong_seq, (int32_t)corr, __ATOMIC_RELEASE);
            return;
        }
        if (k == QZ_IPC_CTL_PFAIL) {
            /* Forwarding-failure receipt from an intermediate node (corr = original seq):
             * qz_ping_path returns -1 quickly (path missing / no such child slot)
             * instead of waiting out the timeout. */
            __atomic_store_n(&rt->ping_fail, (int32_t)corr, __ATOMIC_RELEASE);
            return;
        }
    }

    /* The payload copy with the same semantics as the thread backend happens inside
     * qz_out_push_ex (len+1, NUL). MESSAGE frames carry C-layer provenance packed
     * into envelope.corr (origin: bits 0-1, context: bit 2, worker id: bits 3+). */
    if (kind == IPC_ENV_KIND_MESSAGE) {
        unsigned u = (unsigned)corr;
        int origin = (int)(u & 3u);
        int context = (int)((u >> 2) & 1u);
        int worker_id = (int)(u >> 3);
        qz_out_push_ex(rt, (const char *)payload, len, origin, context, worker_id);
    } else {
        qz_out_push_ex(rt, (const char *)payload, len,
                       QZ_MESSAGE_SOURCE_RUNTIME, QZ_MESSAGE_CONTEXT_MAIN, 0);
    }
}

/* -- Inbound wakeup (host-side thread) --
 * Drain the host inbound FIFO -> wrap in envelopes and write to the channel. FIFO
 * ordering is the basis of the idle protocol: CONTROL{idle} shares queue and order
 * with host messages, so when the main RT receives an idle request the host messages
 * ahead of it are necessarily already in the channel (§6.1 s "pending write count W"
 * is guaranteed by single-channel ordering, no explicit counter needed). */
static void host_wake_cb(uv_async_t *a)
{
    qz_t *rt = (qz_t *)a->data;
    if (__atomic_load_n(&rt->shutting_down, __ATOMIC_ACQUIRE)) return;

    qz_msg_t *m;
    while ((m = qz_msg_pop(rt)) != NULL) {
        if (!rt->proc) break;
        /* CTL-1: the envelope target of a control command comes from the "target"
         * field of the command JSON (default 1 = main RT). Under ISOLATED the host
         * has a single channel to the main RT; target>1 is forwarded downward by the
         * main RT via its local slot table (§2.2 hop-by-hop relative addressing).
         * A write failure (peer dead / channel broken) does not terminate anything
         * extra: EOF on the read side winds this loop down too; the thread backend s
         * post is likewise "enqueue and return". */
        int32_t target = m->flags
                             ? qz_ctl_cmd_target(m->data, m->len)
                             : QZ_IPC_MAIN_ID;
        qz_proc_post(rt->proc, QZ_IPC_HOST_ID, target,
                       m->flags ? IPC_ENV_KIND_CONTROL : IPC_ENV_KIND_MESSAGE,
                       0,
                       (const uint8_t *)m->data, (uint32_t)m->len);
    }
}

/* -- Library host-side thread (M-P2 form regression) --
 * Only does channel I/O (JS runs in the main RT process) + outbound into the
 * mailbox. On the exit path this thread winds down exclusively: three-stage
 * termination of the main RT (§9.2; the <=2s wall-clock freeze for a hung main RT
 * falls here, the calling thread only joins -- I5 clause 2 revived) -> close handles
 * -> drain close callbacks -> close the loop. */
static void host_thread_main(void *arg)
{
    qz_t *rt = (qz_t *)arg;

    while (!__atomic_load_n(&rt->shutting_down, __ATOMIC_ACQUIRE)) {
        uv_run(&rt->loop, UV_RUN_ONCE);
        if (__atomic_load_n(&rt->shutting_down, __ATOMIC_ACQUIRE)) break;
        /* Main RT exited (idle self-exit / crash) -> channel EOF -> proc DEAD -> host-side thread winds down. */
        if (rt->proc && rt->proc->state == QZ_PROC_DEAD) {
            __atomic_store_n(&rt->shutting_down, 1, __ATOMIC_RELEASE);
            break;
        }
    }

    /* msgq convention: pop only frees the previous head, the last consumed (or
     * unconsumed) node stays on msg_head -- drain the inbound queue and free the
     * trailing node (otherwise the last CONTROL{idle} leaks along with rt). This
     * thread is the final consumer of the inbound FIFO and shutting_down is set. */
    qz_msg_t *m;
    while ((m = qz_msg_pop(rt)) != NULL) {}
    if (rt->msg_head != &rt->msg_stub) qz_msg_free(rt->msg_head);
    rt->msg_head = &rt->msg_stub;

    /* If the main RT is still alive (destroy path): three-stage termination (§9.2) --
     * CONTROL{shutdown} -> timeout -> SIGKILL + waitpid reap. Equivalent to the join
     * of the thread backend: destroy blocks until the main RT has really exited
     * (worst case = the termination timeout), but freezes on this thread. */
    if (rt->proc) {
        qz_proc_terminate(rt->proc, QZ_IPC_TERMINATE_TIMEOUT_MS);
        qz_proc_free(rt->proc);
        rt->proc = NULL;
    }
    if (!uv_is_closing((uv_handle_t *)&rt->wake))
        uv_close((uv_handle_t *)&rt->wake, NULL);
    uv_run(&rt->loop, UV_RUN_DEFAULT);   /* run all close callbacks (including proc reclaim) */
    qz_close_loop(&rt->loop);
    /* close-failed: still free rt (uv_loop_t is embedded in it by value) -- see the
     * trade-off note in qz_close_loop. */

    if (!__atomic_load_n(&rt->thread_ready, __ATOMIC_ACQUIRE)) {
        rt->ready_err = -1;
        __atomic_store_n(&rt->thread_ready, 1, __ATOMIC_RELEASE);
    }
}

/* Stop the host-side thread and wrap up (does not free rt -- the caller decides
 * between create-failure cleanup and destroy). thread_joined is an idempotence
 * gate: a double join is UB. */
static void host_stop_thread(qz_t *rt)
{
    if (!__atomic_load_n(&rt->shutting_down, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&rt->shutting_down, 1, __ATOMIC_RELEASE);
        uv_async_send(&rt->wake);
    }
    if (!__atomic_load_n(&rt->thread_joined, __ATOMIC_ACQUIRE)) {
        uv_thread_join(&rt->thread);
        __atomic_store_n(&rt->thread_joined, 1, __ATOMIC_RELEASE);
    }
}

int qz_host_start(qz_t *rt)
{
    /* loop must be initialized first: qz_proc_spawn uses parent->loop for uv_pipe_init. */
    if (uv_loop_init(&rt->loop) != 0) return -1;

    /* Initial source and bytecode both go to the mainRT over a pipe (--script-stdin /
     * --bytecode-stdin), never to disk. They stack independently (source first, then
     * bytecode, per qzjs.h); the parent writes one frame each in that fixed order. */
    const char *script_src = rt->config.initial_script;
    size_t script_len = script_src ? strlen(script_src) : 0;
    const void *bytecode_src = NULL;
    size_t bytecode_len = 0;
    if (rt->config.initial_bytecode && rt->config.initial_bytecode_len) {
        bytecode_src = rt->config.initial_bytecode;
        bytecode_len = rt->config.initial_bytecode_len;
    }

    char fd_arg[16];
    snprintf(fd_arg, sizeof fd_arg, "%d", QZ_IPC_CHANNEL_FD);
    char debug_arg[16];
    snprintf(debug_arg, sizeof debug_arg, "%d", rt->config.debug);
    /* gc_arg shares scope with fd_arg/debug_arg: argv holds pointers to them until
     * spawn returns (qz_proc_spawn forks+execs synchronously); a nested block would dangle. */
    char gc_arg[32];
    gc_arg[0] = '\0';
    if (rt->config.gc_threshold > 0)
        snprintf(gc_arg, sizeof gc_arg, "%zu", rt->config.gc_threshold);
    char seed_arg[32];
    seed_arg[0] = '\0';
    if (rt->config.random_seed != 0)
        snprintf(seed_arg, sizeof seed_arg, "%llu", (unsigned long long)rt->config.random_seed);
    /* ml_arg like gc_arg/seed_arg: argv holds the pointer until spawn returns. */
    char ml_arg[32];
    ml_arg[0] = '\0';
    if (rt->config.memory_limit > 0)
        snprintf(ml_arg, sizeof ml_arg, "%zu", rt->config.memory_limit);
    char hc_arg[32];
    hc_arg[0] = '\0';
    if (rt->config.hardware_concurrency > 0)
        snprintf(hc_arg, sizeof hc_arg, "%u", rt->config.hardware_concurrency);
    int fs_n = 0, env_n = 0, net_n = 0;
    if (rt->config.fs_allowlist)
        while (rt->config.fs_allowlist[fs_n]) fs_n++;
    if (rt->config.env_allowlist)
        while (rt->config.env_allowlist[env_n]) env_n++;
    if (rt->config.net_allowlist)
        while (rt->config.net_allowlist[net_n]) net_n++;
    size_t argv_cap = 40 + (size_t)(fs_n + env_n + net_n) * 2;
    char **argv = (char **)calloc(argv_cap, sizeof(char *));
    if (!argv) {
        qz_close_loop(&rt->loop);
        return -1;
    }
    int n = 0;
    argv[n++] = (char *)"qzjs-rt";
    argv[n++] = (char *)"--qzjs-rt-server";
    argv[n++] = (char *)"--parent-fd";
    argv[n++] = fd_arg;
    argv[n++] = (char *)"--worker-backend";
    argv[n++] = (char *)(rt->config.worker_backend == QZ_WORKER_BACKEND_PROCESS
                             ? "process" : "thread");
    if (script_src && script_len > 0) {
        argv[n++] = (char *)"--script-stdin";
    }
    if (bytecode_src && bytecode_len > 0) {
        argv[n++] = (char *)"--bytecode-stdin";
    }
    /* The debug bits go to the mainRT. qz_runtime_init's DAP auto-attach decision
     * reads rt->config.debug (`rt->config.debug & 0x2` in qzjs.c), and the runtime
     * lives only in the mainRT process (the host process has just a channel stub) --
     * without this, debug set through qz_config_t's public field silently has no
     * effect under ISOLATED (the default process model), with no diagnostics. The
     * CLI goes through the QZ_DEBUG env var (inherited by exec), which is why the
     * CLI never exposed the gap; library hosts are the ones hurt. */
    if (rt->config.debug) {
        argv[n++] = (char *)"--debug";
        argv[n++] = debug_arg;
    }
    /* per_context_bytecode: op:"context" new runs in the **mainRT process**, while
     * the value set through qz_config_t exists only in the host process's rt->config.
     * Without this, the switch silently becomes 0 under ISOLATED (the default process
     * model) -- each document context misses the host's initial_bytecode, all bridge
     * functions are gone, and the new realm sees only "xxx is not defined". A bare
     * flag suffices: 0 (the default) is not passed. */
    if (rt->config.per_context_bytecode) {
        argv[n++] = (char *)"--per-context-bytecode";
    }
    /* CTL-2: pass the control-plane tier and endpoint path to the mainRT (the runtime
     * lives in the mainRT process; the host process has only a channel stub and does
     * not listen on the endpoint). argv is needed only during spawn (synchronous fork+exec). */
    if (rt->config.control_plane == QZ_CONTROL_IN_PROC ||
        rt->config.control_plane == QZ_CONTROL_LOCAL) {
        argv[n++] = (char *)"--control-plane";
        argv[n++] = (char *)(rt->config.control_plane == QZ_CONTROL_LOCAL
                                 ? "local" : "in-proc");
        if (rt->config.control_pipe_path) {
            argv[n++] = (char *)"--control-pipe";
            argv[n++] = (char *)rt->config.control_pipe_path;
        }
    }
    /* Deterministic memory (constraint 3): gc_threshold decides the mainRT's implicit
     * GC policy, and the runtime lives only in the mainRT process -- without this the
     * value set through qz_config_t silently has no effect (the same gap as debug).
     * Semantics: 0 = implicit GC off (default), >0 = threshold safety net. */
    if (rt->config.gc_threshold > 0) {
        argv[n++] = (char *)"--gc-threshold";
        argv[n++] = gc_arg;
    }
    /* Deterministic randomness (constraint 3): random_seed takes effect only in the
     * mainRT process (contexts are created there) -- without this the seed set through
     * qz_config_t silently has no effect (the same gap as gc/debug). Semantics:
     * 0 = clock seeding (default), !=0 = deterministic seed. */
    if (rt->config.random_seed != 0) {
        argv[n++] = (char *)"--seed";
        argv[n++] = seed_arg;
    }
    /* Hard heap cap (constraint 3): memory_limit takes effect only in the mainRT
     * process (contexts are created there) -- without this the limit set through
     * qz_config_t silently has no effect (the same gap as gc/seed/debug). Semantics:
     * 0 = unlimited (default), >0 = heap byte cap. */
    if (rt->config.memory_limit > 0) {
        argv[n++] = (char *)"--memory-limit";
        argv[n++] = ml_arg;
    }
    if (rt->config.hardware_concurrency > 0) {
        argv[n++] = (char *)"--hardware-concurrency";
        argv[n++] = hc_arg;
    }
    if (rt->config.strict_mode) {
        argv[n++] = (char *)"--strict";
        if (rt->config.sandbox_root) {
            argv[n++] = (char *)"--sandbox-root";
            argv[n++] = (char *)rt->config.sandbox_root;
        }
        for (int i = 0; i < fs_n; i++) {
            argv[n++] = (char *)"--fs-allow";
            argv[n++] = (char *)rt->config.fs_allowlist[i];
        }
        for (int i = 0; i < env_n; i++) {
            argv[n++] = (char *)"--env-allow";
            argv[n++] = (char *)rt->config.env_allowlist[i];
        }
        for (int i = 0; i < net_n; i++) {
            argv[n++] = (char *)"--net-allow";
            argv[n++] = (char *)rt->config.net_allowlist[i];
        }
    }
    argv[n] = NULL;

    rt->proc = qz_proc_new();
    if (!rt->proc) {
        free(argv);
        qz_close_loop(&rt->loop);
        /* close-failed: still free rt (uv_loop_t is embedded in it by value) -- see the
     * trade-off note in qz_close_loop. */
        return -1;
    }

    /* The companion binary qzjs-rt is located by the M-P1 resolution chain (explicit
     * path -> QZ_RT_SERVER -> next to /proc/self/exe -> compile-time QZ_RT_PATH);
     * not found = explicit failure. */
    int rc = qz_proc_spawn(rt, rt->proc, NULL, argv,
                            QZ_IPC_ROLE_MAIN, QZ_IPC_MAIN_ID, 1,
                            script_src, script_len,
                            bytecode_src, bytecode_len);
    free(argv);
    if (rc != 0) {
        qz_proc_free(rt->proc);
        rt->proc = NULL;
        qz_close_loop(&rt->loop);
        /* close-failed: still free rt (uv_loop_t is embedded in it by value) -- see the
     * trade-off note in qz_close_loop. */
        return -1;
    }

    /* ready handshake: the mainRT evals the initial script first and emits ready after
     * (rt_main.c), so top-level postMessage frames can reach the channel before
     * CONTROL{ready}. Before registering the read callback, do blocking raw-fd frame
     * reads until ready -- frames before ready are buffered (over the cap = protocol
     * error, explicit failure 5.3), then start_read_cb's replay path puts them straight
     * into the mailbox (before qz_create returns, still on the calling thread; the
     * mailbox is MPSC + fd signaled, so no race with writes after the host-side thread
     * starts, and no wake async is needed -- pre-ready replay sends no wake).
     * ready:0 / EOF / timeout / decode failure = explicit failure (5.3, never a silent
     * downgrade). */
    int ready_ok = 0;
    int rw = qz_proc_wait_ready_raw(rt->proc,
                                      qz_now_ms() + QZ_IPC_HANDSHAKE_TIMEOUT_MS,
                                      &ready_ok);
    if (rw < 0 || !ready_ok) {
        fprintf(stderr, "qzjs: mainRT ready handshake failed (%s)\n",
                rw < 0 ? "read error / EOF / timeout" : "ready reported error");
        rt->ready_err = -1;
        if (rt->proc) { qz_proc_free(rt->proc); rt->proc = NULL; }
        uv_run(&rt->loop, UV_RUN_DEFAULT);
        qz_close_loop(&rt->loop);
        /* close-failed: still free rt (uv_loop_t is embedded in it by value) -- see the
     * trade-off note in qz_close_loop. */
        return -1;
    }
    __atomic_store_n(&rt->thread_ready, 1, __ATOMIC_RELEASE);

    /* wake must be initialized before start_read_cb (H1 invariant, keeping the M-P6
     * lesson): start_read_cb registers the read callback and immediately replays
     * pre-ready frames synchronously -- if a replayed message hits any uv path or a
     * later caller post, an uninitialized wake (loop==NULL) crashes on a null pointer;
     * starting the host-side thread also assumes wake is ready. */
    rt->wake.data = rt;
    if (uv_async_init(&rt->loop, &rt->wake, host_wake_cb) != 0) {
        rt->ready_err = -1;
        if (rt->proc) { qz_proc_free(rt->proc); rt->proc = NULL; }
        uv_run(&rt->loop, UV_RUN_DEFAULT);
        qz_close_loop(&rt->loop);
        /* close-failed: still free rt (uv_loop_t is embedded in it by value) -- see the
     * trade-off note in qz_close_loop. */
        return -1;
    }

    /* Inbound: envelope -> host_proc_msg_cb (read callback on the library host-side
     * thread) + synchronous replay of pre-ready frames into the mailbox (see above). */
    qz_proc_start_read_cb(rt->proc, host_proc_msg_cb, rt);

    if (uv_thread_create(&rt->thread, host_thread_main, rt) != 0) {
        rt->ready_err = -1;
        __atomic_store_n(&rt->shutting_down, 1, __ATOMIC_RELEASE);
        if (rt->proc) { qz_proc_free(rt->proc); rt->proc = NULL; }
        if (!uv_is_closing((uv_handle_t *)&rt->wake))
            uv_close((uv_handle_t *)&rt->wake, NULL);
        uv_run(&rt->loop, UV_RUN_DEFAULT);
        qz_close_loop(&rt->loop);
        /* close-failed: still free rt (uv_loop_t is embedded in it by value) -- see the
     * trade-off note in qz_close_loop. */
        return -1;
    }
    return 0;
}

int qz_host_post(qz_t *rt, const char *json, size_t len)
{
    if (!rt || rt->magic != QZ_MAGIC || !json) return -1;
    if (__atomic_load_n(&rt->shutting_down, __ATOMIC_ACQUIRE)) return -1;
    int rc = qz_msg_push(rt, json, len, QZ_MSG_SRC_HOST, 0);
    if (rc == 0) uv_async_send(&rt->wake);
    return rc;
}

void qz_host_wait_idle(qz_t *rt)
{
    if (!rt || rt->magic != QZ_MAGIC) return;
    /* Idempotent: after teardown (a second wait_idle call / after destroy) never push
     * again -- wake is closed and its callback has run (loop==NULL), so uv_async_send
     * would be UB. */
    if (__atomic_load_n(&rt->thread_joined, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&rt->wait_idle, 1, __ATOMIC_RELEASE);
    /* CONTROL{idle} goes through the same FIFO: queued after every delivered host message. */
    if (qz_msg_push(rt, QZ_IPC_CTL_IDLE_REQ,
                      strlen(QZ_IPC_CTL_IDLE_REQ),
                      QZ_MSG_SRC_HOST, 1) == 0)
        uv_async_send(&rt->wake);

    /* Block until ack or EOF (6.1) then join: the mainRT drains, acks and exits; the
     * host-side thread sees EOF/DEAD and finishes -> join returns (the thread backend
     * joins the RT thread). For a crash EOF, the error frame enters the mailbox before
     * shutting_down (host_proc_msg_cb ordering G), so after join returns the frame is
     * necessarily in the mailbox -- recv after wait_idle returns and before free gets it.
     * No spinning on idle_ack/shutting_down first: join waits for the host-side thread
     * to exit, which always happens after shutting_down is set, and idle_ack means the
     * mainRT is exiting (rt_main breaks on ack) -- join covers every spin exit condition,
     * and a join follows the spin anyway, so the spin contributes nothing to the return
     * time and only burns CPU (measured: a full core). */
    uv_thread_join(&rt->thread);
    __atomic_store_n(&rt->thread_joined, 1, __ATOMIC_RELEASE);
}

/* -- Liveness ping (host -> mainRT, detects whether the peer uv loop is blocked) --
 * Send CONTROL{"qzjs":1,"ping":1} (corr = monotonic seq) -> poll for PONG with
 * backoff (the peer's C read callback answers directly, no JS/msgq; the library
 * host-side thread fills it in) -> echoed seq matched = loop responsive; not matched
 * by the deadline = peer loop blocked (or dead -- death has its own EOF path).
 * Single flight: only one ping in flight per rt (host thread API; the caller
 * guarantees it is not used concurrently). */
int qz_ping(qz_t *rt, int32_t timeout_ms)
{
    if (!rt || rt->magic != QZ_MAGIC) return -1;
    if (!rt->proc || rt->proc->state != QZ_PROC_RUN) return -1;
    if (__atomic_load_n(&rt->shutting_down, __ATOMIC_ACQUIRE)) return -1;

    int32_t seq = __atomic_add_fetch(&rt->ping_seq, 1, __ATOMIC_ACQ_REL);
    if (qz_proc_post(rt->proc, QZ_IPC_HOST_ID, QZ_IPC_MAIN_ID,
                       IPC_ENV_KIND_CONTROL, seq,
                       (const uint8_t *)QZ_IPC_CTL_PING_MSG,
                       (uint32_t)(sizeof QZ_IPC_CTL_PING_MSG - 1)) < 0)
        return -1;

    int64_t deadline = qz_now_ms() + timeout_ms;
    int step_us = 100;
    while (__atomic_load_n(&rt->pong_seq, __ATOMIC_ACQUIRE) < seq) {
        if (qz_now_ms() >= deadline) return 1;   /* timeout = peer loop blocked */
        if (__atomic_load_n(&rt->shutting_down, __ATOMIC_ACQUIRE)) return -1;
        qz_ping_backoff(&step_us);
    }
    return 0;   /* PONG matched within the deadline = peer loop responsive */
}

    /* ISOLATED side of the cross-model entry: forward directly (the THREAD side reports unmeasurable in qzjs.c). */
int qz_ping_if_available(qz_t *rt, int32_t timeout_ms)
{
    return qz_ping(rt, timeout_ms);
}

int qz_ping_path_if_available(qz_t *rt, const int32_t *path, int path_len,
                             int32_t timeout_ms)
{
    return qz_ping_path(rt, path, path_len, timeout_ms);
}

void qz_host_destroy(qz_t *rt)
{
    if (!rt || rt->magic != QZ_MAGIC) return;
    host_stop_thread(rt);   /* mainRT termination+reaping happens on the host-side thread; this only joins */
    qz_mailbox_teardown(rt);
    free((void *)rt->config.initial_script);
    free((void *)rt->config.initial_bytecode);
    free(rt->strict_root);
    if (rt->strict_env_allow) {
        for (char **p = rt->strict_env_allow; *p; p++) free(*p);
        free(rt->strict_env_allow);
    }
    if (rt->strict_fs_allow) {
        for (char **p = rt->strict_fs_allow; *p; p++) free(*p);
        free(rt->strict_fs_allow);
    }
    if (rt->strict_net_allow) {
        for (char **p = rt->strict_net_allow; *p; p++) free(*p);
        free(rt->strict_net_allow);
    }
    free(rt);
}
