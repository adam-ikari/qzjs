/* Internal function prototypes (the cross-call surface of the .c files). All symbols use C linkage. */
#ifndef QZ_RT_H
#define QZ_RT_H

#include "base/qz_core.h"
#include "base/polyfill.h"

#ifdef __cplusplus
extern "C" {
#endif



/* thread.c — the qzjs thread: uv loop + wake dispatch + microtask flush */
void qz_thread_main(void *arg);
/* Idle check (thread.c): no active handles besides the internal wake async /
 * always-active IPC pipes, and the inbound queue is empty → 1. Shared by the thread
 * backend main loop and the M-P2 main RT process. */
int qz_loop_idle(qz_t *rt);

/* M-P2: the host↔main RT process-split path is compiled in (ISOLATED, non-mock builds). */
#if defined(QZ_PROCESS_MODEL_ISOLATED) && !defined(QZ_USE_MOCK_LIBUV)
#define QZ_HOST_SPLIT 1
/* rt_host.c — host-side main RT channel backend + library-managed host-side thread
 * (M-P7 sovereignty restored): loop_init → write the blob to disk → spawn the main RT →
 * raw-fd synchronous wait for CONTROL{ready} (pre-ready frames stashed) → wake init →
 * register read callbacks (replay pre-ready frames into the mailbox) → start the library
 * host-side thread (uv_run ONCE loop + EOF/DEAD detection + reaps the main RT itself on
 * the exit path: the ≤2s three-stage termination budget is confined to the host-side
 * thread, the calling thread only joins). The channel handle sits on the rt's embedded
 * loop; outbound messages always go to the mailbox, qzjs calls no host functions.
 * qz_host_start returns 0 = ready; non-zero = explicit failure (no fallback, §5.3).
 * qz_host_destroy frees the rt itself. */
int  qz_host_start(qz_t *rt);
int  qz_host_post(qz_t *rt, const char *json, size_t len);
void qz_host_wait_idle(qz_t *rt);
void qz_host_destroy(qz_t *rt);
#endif

/* qzjs.c — runtime init / eval / teardown (called from thread.c) */
int  qz_runtime_init(qz_t *rt);
int  qz_eval_internal(qz_t *rt, const char *script, char **err);
int  qz_eval_bytecode_internal(qz_t *rt, const uint8_t *code, size_t len,
                                 char **err);
void qz_thread_teardown(qz_t *rt);
#ifdef QZ_DEBUG_SUPPORT
/* debugger_dap.c — service the DAP stdin channel from the qzjs thread while
 * the debuggee is NOT paused (the paused loop runs inside on_stopped).
 * Called by the DAP poll timer so an idle uv_run never blocks forever on a
 * DAP pause/setBreakpoints/disconnect that arrived on stdin. */
void qz_dap_service(qz_t *rt);
#endif

/* vm_core.c — tick primitive: drains JS microtasks / pending jobs (the former
 * qz_flush_microtasks from host/thread.c, moved up in M3). Pure quickjs, no libuv;
 * the host calls it after each uv_run round so module progress is pulled
 * (§5.4 tick pull model). */
int qz_tick(qz_t *rt);
#ifndef QZ_VM_GUEST
/* worker.c — worker-runtime inbound dispatch: raw cloned bytes →
 * __qz_dispatch__(bytes, 0, kind). Used by the worker thread loop AND by the
 * process-backend child (rt_main.c) — same shim semantics. kind is projected
 * from the msgq flags (qz_msg_kind) so the port layer can tell a
 * PORT_TRANSFER frame from a plain MESSAGE. */
void qz_worker_dispatch(qz_t *rt, qz_msg_t *m);

/* worker.c — real-thread Web Workers. Parent-thread-only API (the parent qzjs
 * thread is the only one touching the workers table). qz_worker_create blocks
 * until the worker thread is ready; on failure sets *out_err (qz_err_t) and
 * returns NULL. */
qz_worker_t *qz_worker_create(qz_t *parent, const char *script, int *out_err);
void qz_worker_post(qz_t *parent, qz_worker_t *w,
                      const uint8_t *bytes, size_t len, uint8_t flags);
void qz_worker_terminate(qz_t *parent, qz_worker_t *w);
qz_worker_t *qz_worker_get(qz_t *parent, int id);
void qz_worker_free(qz_worker_t *w);
/* IPC-pipe exemption check for JS-managed process handles (pal.processSpawn) --
 * replaces the removed qz_worker_is_proc_handle (C-level process worker split,
 * Phase C). Defined in ipc_process.c; thread.c exempts these always-active pipes
 * in wait_idle. */
int qz_proc_handle_is_pipe(qz_t *rt, uv_handle_t *h);

/* qzjs.c — the **single** entry for explicit GC drive points (constraints ③ ⑤):
 * runs JS_RunGC once and accounts for it (rt->gc_runs/gc_last_us/gc_total_us). Every
 * explicit drive point (rt_main.c's wake safepoint, thread.c's qz_wake_cb, the
 * control-plane "gc" op) goes through it so the count has no holes. Host side only
 * (the guest has no control plane and no uv_hrtime). */
void qz_gc_drive(qz_t *rt);
#endif /* !QZ_VM_GUEST */

/* context.c — context lifecycle helpers */
qz_ctx_t *qz_get_active_ctx(qz_t *rt);
JSContext *qz_get_active_jsctx(qz_t *rt);
qz_ctx_t *qz_get_ctx_by_id(qz_t *rt, int context_id);
/* context.c (VM kernel) — realm lifecycle: only creates/tears down the JSContext and
 * registers it in rt->contexts. Boundary wiring (pal / polyfill / extension init) lives
 * in host/ctx_orchestrate.c, see IN_MODULE_DESIGN.md §5.2/§5.3. */
qz_ctx_t *qz_ctx_create(qz_t *rt, const qz_config_t *config);
qz_ctx_t *qz_ctx_create_at(qz_t *rt, int slot);   /* build a realm at a given slot (used by host restore) */
void qz_ctx_destroy(qz_t *rt, qz_ctx_t *ctx);

/* ctx_orchestrate.c (host) — boundary wiring + multiple contexts + soft
 * suspend/resume (Task 5). All called from the parent (main context) thread; the host
 * only sees the main context, and spawn/suspend/resume/destroy are driven by the
 * polyfill's qzContext through the bridge. If the target ctx_id == active (the ctx
 * currently executing JS) it returns QZ_ERR_BUSY -- you cannot suspend/destroy/rebuild
 * the context you are running in. */
qz_ctx_t *qz_ctx_create_host(qz_t *rt, const qz_config_t *config);  /* create + wire_up */
void qz_ctx_destroy_host(qz_t *rt, qz_ctx_t *ctx); /* extension destroy + resource cleanup + qz_ctx_destroy */
int qz_ctx_wire_up(qz_t *rt, qz_ctx_t *ctx);       /* boundary wiring after the realm is built; rolls back and returns -1 on failure */
int qz_ctx_spawn(qz_t *rt, const char *init_script);   /* returns a ctx id or <0 */
int qz_ctx_serialize(qz_t *rt, int ctx_id, const char *state_path);
int qz_ctx_rebuild(qz_t *rt, int ctx_id, const char *script_ref, const char *state_path);
int qz_ctx_destroy_id(qz_t *rt, int ctx_id);

/* bridge.c — recover qz_t* from a JSRuntime* (finalizers get JSRuntime*).
 * Returns NULL if the runtime was not created by qzjs (magic check). */
qz_t *qz_get_rt_from_jsrt(JSRuntime *jsrt);

/* bridge.c — recover qz_t* from a JSContext* (non-static so extensions
 * with a JSContext* can use it). Equivalent to qz_get_rt_from_jsrt. */
qz_t *qz_get_rt_from_ctx(JSContext *ctx);
#ifndef QZ_VM_GUEST
/* Internal pal object for the context (borrowed; extensions register hooks on it). */
JSValue qz_ctx_get_pal_obj(JSContext *ctx);
/* Internal namespace object / function lookup (never installed on globalThis). */
JSValue qz_ctx_get_internal_obj(JSContext *ctx);
JSValue qz_ctx_get_internal_fn(JSContext *ctx, const char *name);
/* Evaluate the worker boot bytecode with a temporary internal pal injection. */
int qz_eval_worker_boot(qz_t *rt, char **err);
#ifdef QZ_USE_MOCK_LIBUV
/* Test-only: mirror internal namespace members onto globalThis as accessors. */
void qz_test_expose_internal(JSContext *ctx);
#endif
#endif
void qz_ctx_cleanup_resources(qz_t *rt, qz_ctx_t *ctx);

/* ext_lifecycle.c (src/qzvm) — extension lifecycle hooks */
int qz_ext_init_all(qz_t *rt, qz_ctx_t *ctx);
void qz_ext_destroy_all(qz_t *rt, qz_ctx_t *ctx);
int qz_ext_suspend_all(qz_t *rt, qz_ctx_t *ctx);
int qz_ext_resume_all(qz_t *rt, qz_ctx_t *ctx);

/* bridge.c — creates the internal pal JS object (per-context version) */
JSValue qz_create_pal_object_ctx(qz_t *rt, qz_ctx_t *ctx);


/* bridge.c — dispatch an inbound message to the main context's
 * __qz_dispatch__ (source 0 = host JSON, parsed; >0 = worker bytes). */
#ifndef QZ_VM_GUEST
void qz_dispatch_message(qz_t *rt, qz_msg_t *m);
#endif /* !QZ_VM_GUEST */

/* bridge.c — free a qz_cb_data_t: releases resolve/reject JSValues and
 * calls js_free on the allocation.  Safe to call with NULL. */
void qz_free_cb_data(JSContext *ctx, void *cbd);

/* bridge.c — cancel a live timer slot: uv_stop + uv_close (struct freed by
 * the close callback) + free resolve/cbd.  Used by js_pal_timer_stop and by
 * qz_ctx_cleanup_resources (context.c).  Safe when the slot is NULL. */
void qz_timer_cancel(qz_ctx_t *cctx, int idx);

/* uv_io.c — async I/O entry points.  Done callbacks fire on the qzjs
 * thread's loop (execution model A), so the bridge JS_Calls resolve/reject directly.
 * rt->loop / rt->store are owned here; qzjs.c frees rt->store at teardown. */
void uv_io_storage_get(qz_t *rt, const char *key,
                       qz_io_done_t cb, void *cb_data);
void uv_io_storage_set(qz_t *rt, const char *key,
                       const char *value, size_t value_len,
                       qz_io_done_t cb, void *cb_data);
void uv_io_storage_del(qz_t *rt, const char *key,
                       qz_io_done_t cb, void *cb_data);
/* Zero-copy fs_read: alloc_fn runs on the qzjs loop thread right after open,
 * with the file size from fstat; it returns a backing store that receives the
 * bytes directly (no intermediate copy). On success the backing is handed to
 * the done callback and NOT freed by uv_io; on read error free_fn releases it
 * before the done callback fires. If alloc_fn returns NULL (or the file grows
 * past the backing store) uv_io falls back to a plain malloc buffer and the
 * done callback must synthesize the result. */
typedef void *(*qz_fs_alloc_fn)(void *ud, size_t size, void **owner);
typedef void (*qz_fs_free_fn)(void *ud, void *owner);
void uv_io_fs_read_ex(qz_t *rt, const char *path,
                      qz_io_done_t cb, void *cb_data,
                      qz_fs_alloc_fn alloc_fn, qz_fs_free_fn free_fn,
                      void *alloc_ud);
void uv_io_fs_read(qz_t *rt, const char *path,
                   qz_io_done_t cb, void *cb_data);
void uv_io_fs_write(qz_t *rt, const char *path,
                    const char *data, size_t data_len,
                    qz_io_done_t cb, void *cb_data);
void uv_io_fs_mkdir(qz_t *rt, const char *path,
                    qz_io_done_t cb, void *cb_data);
void uv_io_fs_stat(qz_t *rt, const char *path,
                   qz_io_done_t cb, void *cb_data);
void uv_io_fs_rmdir(qz_t *rt, const char *path,
                    qz_io_done_t cb, void *cb_data);
void uv_io_fs_exists(qz_t *rt, const char *path,
                     qz_io_done_t cb, void *cb_data);
void uv_io_http_abort(qz_t *rt);

/* Parse rt->ca_pem (trust roots appended by qz_add_ca_pem) into chain, with append
 * semantics. Internal function (exists only in TLS builds), exposed so regression
 * tests can verify it directly -- see the note in uv_io.c: tests must call production
 * code, not reproduce the mbedtls parse themselves. */
#if QZ_WITH_TLS
/* Forward declaration of mbedtls_x509_crt (this header does not include mbedtls
 * headers, same approach as struct uv_io_http_op_t); the implementation in uv_io.c
 * uses the real type. */
struct mbedtls_x509_crt;
int uv_io_tls_load_host_ca(qz_t *rt, struct mbedtls_x509_crt *chain);
#endif
/* Abort a specific in-flight streaming HTTP op by id (pal.httpRequestAbort).
 * Safe to call with a stale/unknown id: no-op. */
void uv_io_http_abort_by_id(qz_t *rt, uint64_t op_id);
/* Strict-mode network gate (bridge.c): returns 1 when !strict_mode or when
 * host:port matches rt->strict_net_allow (exact host or "*.suffix" subdomain
 * wildcard, exact port). Enforced at the primitive boundaries: HTTP requests,
 * tcpConnect and tcpListen. */
int qz_net_allowed(qz_t *rt, const char *host, int port);
void uv_io_http_request(qz_t *rt, const char *url, const char *method,
                        const char *headers, const char *body, size_t body_len,
                        qz_io_done_t cb, void *cb_data);
/* Returns the op id (uint64) of the started streaming request, or 0 if it
 * failed synchronously (invalid args / OOM / bad proxy URL / no TLS). */
uint64_t uv_io_http_request_stream(qz_t *rt, const char *url, const char *method,
                                   const char *headers, const char *body,
                                   size_t body_len, qz_io_stream_ops_t *ops);
void uv_io_fs_remove(qz_t *rt, const char *path,
                     qz_io_done_t cb, void *cb_data);
void uv_io_fs_list(qz_t *rt, const char *path,
                   qz_io_done_t cb, void *cb_data);

/* uv_io.c — synchronous helpers the bridge inlines (time_now uses uv_now on
 * rt->loop; hrtime/log/random_bytes are standalone). */
/* control.c — CTL-0 control plane: command enqueue + dispatch at the wake
 * fork point + receipt table.
 * Design: docs/plans/2026-09-04-control-plane-design.md §1-§3. */
struct qz_ctl_recept_s;
/* Enqueue a control command (producer thread). Always -1 when OFF. */
int qz_control(qz_t *rt, const char *bytes, size_t len);
/* Dispatch at the wake fork point (qzjs thread exclusive): parse JSON, execute by
 * op, build the receipt.
 * WAKE_SAFEPOINT ops run in place (eval/inspect/metrics/interrupt/events.subscribe).
 * IDLE_SAFEPOINT ops (ctx.suspend/ctx.destroy/worker.terminate/runtime.shutdown) go
 * through the wait_idle channel -- CTL-0 only executes the four WAKE commands; IDLE
 * ones return NOT_SUPPORTED. */
#ifndef QZ_VM_GUEST
void qz_control_dispatch(qz_t *rt, qz_msg_t *m);
#endif /* !QZ_VM_GUEST */
/* Called each main-loop round: scan expired receipt entries, send TIMEOUT receipts
 * and reclaim them (qzjs thread exclusive). */
void qz_ctl_reap_timeouts(qz_t *rt);
/* At teardown, reclaim all outstanding receipt entries (no receipt is sent; the
 * initiator times out on its side). */
void qz_ctl_teardown(qz_t *rt);
/* Interrupt handler (QuickJS callback): reads the ctl_interrupt atomic flag. */
int qz_ctl_interrupt_handler(JSContext *ctx, void *opaque);
/* This node's slot id in the parent tree (host 0 / main RT 1 / worker --worker-id). */
int32_t qz_ctl_local_id(qz_t *rt);
/* Receipt table: register a correl entry (producer thread, inserted under the lock).
 * reply_dir is the cross-process return direction (CTL-1): -1 = local mailbox;
 * >=0 = target of the receipt envelope (the command's origin address, hop-by-hop
 * relative addressing, see qz_control_route in control.c).
 * sink is a CTL-2 endpoint connection (when non-NULL the receipt is written back to
 * that connection, taking precedence over reply_dir). */
void qz_ctl_register(qz_t *rt, const char *correl, uint64_t deadline_ns,
                       int32_t reply_dir, void *sink);

/* ── CTL-1: tree routing of envelope CONTROL commands (§2.2 / multi-process §4.3, §7.2) ──
 *
 * Hop-by-hop relative addressing (receiver's view): target == local slot id → local
 * (into msgq with flags=CONTROL); target ∈ {0,1} and not local → up (toward the
 * parent/host); target > 1 → down to local child slot target; no matching channel →
 * drop. source is preserved end to end (it carries the return direction), only target
 * is rewritten hop by hop.
 *
 * local_id: this node's slot id in the parent tree (host 0 / main RT QZ_IPC_MAIN_ID /
 *   worker --worker-id). Called only from the qzjs thread (in the envelope read callback). */
typedef enum {
    QZ_CTL_ROUTE_LOCAL = 0,   /* local hit: into msgq for dispatch */
    QZ_CTL_ROUTE_UP    = 1,   /* up: send on the parent channel (after rewriting target) */
    QZ_CTL_ROUTE_DOWN  = 2,   /* down: send to local child slot target */
    QZ_CTL_ROUTE_DROP  = 3,   /* no matching channel */
} qz_ctl_route_t;

/* Pure function: routing decision (no side effects, easy to unit test). */
qz_ctl_route_t qz_ctl_route_decide(int32_t local_id, int32_t target);

/* Route one CONTROL command envelope (called from the read callback; dropped when OFF,
 * §4.1). Returns 0 = handled. */
int qz_control_route(qz_t *rt, int32_t local_id, int32_t source,
                       int32_t target, const uint8_t *payload, uint32_t len);

/* Optional "target" field of a command JSON (extracted in C; default 1 = the
 * receiver itself). Used by the producer/routing paths; needs no JSContext. */
int32_t qz_ctl_cmd_target(const char *json, size_t len);

/* ── CTL-2: local endpoint + endpoint receipt sink (§2.3) ──
 *
 * The endpoint is only a producer: each JSON line on a connection goes through the
 * same qz_control_sink entry (no second execution path), and the receipt is written
 * back to that connection via the entry's sink; without a sink it goes through the
 * mailbox/envelope path. control_endpoint.c is compiled only in real libuv builds
 * (mock builds have no uv_pipe); under mock, control.c provides no-op stubs for
 * qz_ctl_endpoint_*. */
int  qz_ctl_endpoint_init(qz_t *rt);    /* 0 = listening (bind+listen+0600) */
void qz_ctl_endpoint_close(qz_t *rt);   /* close listener+connections, unlink the endpoint file */
int  qz_ctl_endpoint_owns(qz_t *rt, void *h);   /* idle-exemption predicate */
/* Endpoint connection closed: clear receipt-table entries whose sink points at this
 * connection (prevents dangling). */
void qz_ctl_conn_drop(qz_t *rt, void *conn);
/* Write back on an endpoint connection (one receipt per line; loop thread exclusive). */
void qz_ctl_conn_write(void *conn, const char *json, size_t len);
/* Deliver an inbound CONTROL receipt (target hit locally): per the receipt-table
 * entry, hand the receipt to the endpoint connection / keep forwarding it up the tree
 * or to the mailbox, and consume the entry. */
int qz_ctl_deliver_receipt(qz_t *rt, const uint8_t *payload, uint32_t len);
/* Endpoint command entry: the command JSON's target decides local execution or tree
 * forwarding; receipts always go back to the sink connection (CTL-2 §2.3: the
 * endpoint is only a producer, the execution path is the same as qz_control's).
 *
 * **The return code is the contract; the endpoint uses it to decide whether to send
 * a frame back** (the framing loop in control_endpoint.c):
 *    0   Command accepted (executed locally or forwarded). A successful path forward
 *        has **no** synchronous receipt; it comes back along the tree later.
 *   -2   **Rejected**: missing correl. The endpoint sends one frame ok:false /
 *        code=INVALID_ARG with the correl field explicitly null (nothing to echo, so
 *        null is written rather than omitted).
 *   -3   **Rejected**: a top-level numeric "qzjs" key (a namespace reserved by the
 *        channel layer). code=INVALID_ARG, and the correl **is echoed** (this
 *        command's correl is available: it is validated non-empty first, then the
 *        namespace is checked) -- unlike -2, which is the one with correl:null.
 *   -4   The command could not be enqueued (qz_msg_push failed). There will be **no
 *        receipt**, so the endpoint must send a frame ok:false / code=INTERNAL
 *        right away, otherwise the client waits until timeout for nothing.
 *   -5   Forwarding failed, but the NOT_FOUND frame was already written by this
 *        function (ctl_unregister already done) -- the endpoint **must not** send
 *        another frame for it. Both remote forwarding paths (§8.2's early target_path
 *        return, and a non-path remote target) map to this code.
 *   -1   Everything else (bad rt/magic, control_plane not LOCAL, malloc failure). The
 *        endpoint sends ok:false / code=INTERNAL.
 *
 * In other words: except for 0 and -5, the endpoint sends a frame for **every**
 * non-zero code. The criterion is "can the client tell the outcome of this command
 * from frames on the connection alone" -- if not, it must be told.
 *
 * correl_out (may be NULL): on success the strdup'd copy of the correl, freed by the
 * caller; NULL if none. The endpoint uses it to echo correl in -3 frames -- the
 * protocol pairs by correl, and since -3's correl is available, a receipt frame
 * without correl would be useless to the client.
 *
 * **Known residual issue**: by protocol, -2 frames (missing correl) cannot carry a
 * correl, while reject frames are written **synchronously** but normal receipts
 * **asynchronously**, so when several commands are written at once a client pairing
 * by **position** can get them mismatched (the reject frame for command 2 may arrive
 * before the receipt for command 1). Pairing by correl fixes the -3 case; -2 can only
 * rely on ordering. A full fix would route rejects through the async receipt path too
 * (they would then be subject to the receipt table and timeout reaping), but that is
 * a separate change, not done yet.
 *
 * Frame-level checks live in test/probe_ctl_reject_frames.c (each frame really
 * parsed with cJSON; strstr-based assertions cannot catch "invalid JSON", which the
 * first version of this code ran into). */
int qz_control_endpoint_cmd(qz_t *rt, const char *bytes, size_t len,
                              void *sink, char **correl_out);
/* Enqueue a command with a given receipt sink (NULL = in-process mailbox /
 * cross-process envelope path). */
int qz_control_sink(qz_t *rt, const char *bytes, size_t len, void *sink);

#ifdef __cplusplus
}
#endif

#endif /* QZ_RT_H */
