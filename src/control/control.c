/*
 * qzjs Control Plane -- CTL-0 in-process baseline
 *
 * Control command messages (enqueued, flags=CONTROL) → executed autonomously at
 * the qzjs thread's wake fork point. Outside only sends the "request", the runtime
 * completes it on its own -- same philosophy as the idle safepoint.
 *
 * Command set (the four CTL-0 commands): eval / inspect / metrics / interrupt.
 * interrupt is the only one without a safepoint: an atomic flag takes effect the
 * moment it is posted (§3.9).
 *
 * Receipt table (§1.2): registration precedes enqueue (dispatch is guaranteed to
 * find the entry); consumption and timeout reaping are exclusive to the qzjs thread,
 * serialized by one in-table lock (contention = command enqueue rate). Expired
 * entries are reclaimed at two points: main-loop reap (lazy scan) and claim before
 * dispatch (fail-closed: expired and not yet run → void it, send TIMEOUT, never run
 * it late).
 *
 * Design: docs/plans/2026-09-04-control-plane-design.md §1-§3, §6.
 */

#include "base/qz_rt.h"
/* Unconditional include (it used to be wrapped in #ifndef QZ_USE_MOCK_LIBUV):
 * qz_ipc_ctl_classify moved from ipc_process.c to ipc_ctl.c, and ipc_ctl.c is always
 * compiled, so classify and QZ_IPC_MAIN_ID are available in mock builds too. The
 * conditional include became dead code, which also invalidated one comment (see the
 * QZ_IPC_MAIN_ID line in qz_control_route). */
#include "ipc/ipc_process.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ── Receipt table ── */

struct qz_ctl_recept_s {
    char *correl;           /* strdup'd correl (a simple id: no escape characters) */
    uint64_t deadline_ns;   /* uv_hrtime() + timeout_ms * 1e6 */
    int32_t  reply_dir;     /* CTL-1 return direction: -1 = local mailbox (qz_recv_message);
                             * >=0 = receipt envelope target (the command's origin address) */
    void    *sink;          /* CTL-2 endpoint connection: when non-NULL the receipt is written back to it */
    struct qz_ctl_recept_s *next;
};
/* ── Control command field extraction (producer thread, no JSContext) ──
 *
 * Used only by qz_control (producer thread) to extract the three top-level fields
 * correl/timeout_ms/op. The JSRuntime belongs to the qzjs thread, so the producer
 * thread has no JSContext available, and the interrupt command must be enqueued and
 * take effect even when the runtime is paused/uninitialized -- JS_ParseJSON is not
 * available, so it must be done in C (ruling: docs/architecture/c-js-layering.md §6.6).
 * Full parsing happens in dispatch (qzjs thread) with JS_ParseJSON; here we use the
 * vendored cJSON (user directive: don't hand-roll). correl is by convention a simple
 * id: no escapes/nesting. */

#include <cJSON.h>

/* ── Receipt helpers (qzjs thread) ── */

/* This node's slot id in the parent tree (host 0 / main RT 1 / worker --worker-id).
 * Independent of the ipc backend (compiled in mock builds too), reused by CTL-1
 * routing and forwarding. */
int32_t qz_ctl_local_id(qz_t *rt)
{
    if (rt->worker_self)
        return (int32_t)((qz_worker_t *)rt->worker_self)->id;
    return 1;                   /* QZ_IPC_MAIN_ID: the local label on the main RT channel */
}

#ifndef QZ_USE_MOCK_LIBUV
/* Return send: hand the receipt JSON to the cross-process channel (CTL-1 §2.2
 * "receipts travel back along the tree"). target = return address (the command's
 * origin, hop-by-hop relative addressing): 0/1 → up (parent channel); >1 → down to a
 * local child slot. source is this node's slot id (the "origin" as seen by the parent). */

static void ctl_emit_remote(qz_t *rt, int32_t target,
                            const uint8_t *json, size_t len)
{
    int32_t self = qz_ctl_local_id(rt);
    if (target == 0 || target == 1) {
        qz_ipc_child_emit(self, target, IPC_ENV_KIND_CONTROL,
                            0,
                            json, (uint32_t)len);
        return;
    }
    for (int i = 0; i < QZ_MAX_PROC_HANDLES; i++) {
        qz_proc_handle_t *h = &rt->proc_handles[i];
        if (h->live && h->proc && h->proc->id == target) {
            qz_proc_post(h->proc, self, target, IPC_ENV_KIND_CONTROL,
                           0,
                           json, (uint32_t)len);
            return;
        }
    }
    /* No matching channel: the receipt is dropped (the initiator is bounded by its own timeout). */
}
#else
static void ctl_emit_remote(qz_t *rt, int32_t target,
                            const uint8_t *json, size_t len)
{
    QZ_UNUSED(rt); QZ_UNUSED(target); QZ_UNUSED(json); QZ_UNUSED(len);
}
#endif

/* Look up an entry (return direction + endpoint sink) and remove it (qzjs thread
 * exclusive; the receipt consumption point). */
static int32_t ctl_take_reply(qz_t *rt, const char *correl, void **sink_out)
{
    if (sink_out) *sink_out = NULL;
    if (!correl) return -1;
    int32_t dir = -1;
    uv_mutex_lock(&rt->ctl_lock);
    struct qz_ctl_recept_s **pp = &rt->ctl_pending;
    while (*pp) {
        if (strcmp((*pp)->correl, correl) == 0) {
            struct qz_ctl_recept_s *r = *pp;
            *pp = r->next;
            dir = r->reply_dir;
            if (sink_out) *sink_out = r->sink;
            free(r->correl);
            free(r);
            break;
        }
        pp = &(*pp)->next;
    }
    uv_mutex_unlock(&rt->ctl_lock);
    return dir;
}

/* Receipt outlet: serialize obj (consuming it) and dispatch by sink/reply_dir --
 * endpoint connection first (CTL-2), then cross-process envelope (CTL-1), otherwise
 * the local mailbox (CTL-0 behavior unchanged). */
static void ctl_emit_obj(qz_t *rt, JSContext *ctx, JSValue obj,
                         int32_t reply_dir, void *sink)
{
    JSValue str = JS_JSONStringify(ctx, obj, JS_UNDEFINED, JS_UNDEFINED);
    JS_FreeValue(ctx, obj);
    if (JS_IsException(str)) {
        JS_FreeValue(ctx, str);
        return;
    }
    const char *json = JS_ToCString(ctx, str);
    JS_FreeValue(ctx, str);
    if (!json) return;
    if (sink) {
        qz_ctl_conn_write(sink, json, strlen(json));
    } else if (reply_dir >= 0) {
        ctl_emit_remote(rt, reply_dir, (const uint8_t *)json, strlen(json));
    } else {
        qz_post_to_host(rt, json, strlen(json));   /* outbound funnel (M-P7) */
    }
    JS_FreeCString(ctx, json);
}

/* Build a JSValue receipt object and send it along the return path (consuming
 * obj). The entry is consumed when the receipt is produced (§1.2): endpoint /
 * cross-process commands → connection/envelope; otherwise the host mailbox. */
static void ctl_send_receipt(qz_t *rt, JSContext *ctx, JSValue receipt_obj)
{
    int32_t reply_dir = -1;
    void *sink = NULL;
    JSValue cv = JS_GetPropertyStr(ctx, receipt_obj, "correl");
    const char *correl = JS_ToCString(ctx, cv);
    if (correl) {
        reply_dir = ctl_take_reply(rt, correl, &sink);
        JS_FreeCString(ctx, correl);
    }
    JS_FreeValue(ctx, cv);
    ctl_emit_obj(rt, ctx, receipt_obj, reply_dir, sink);
}

static JSValue ctl_receipt_obj(JSContext *ctx, char *correl, int ok)
{
    JSValue r = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, r, "ctl", JS_TRUE);
    JS_SetPropertyStr(ctx, r, "correl", JS_NewString(ctx, correl ? correl : ""));
    JS_SetPropertyStr(ctx, r, "ok", ok ? JS_TRUE : JS_FALSE);
    free(correl);
    return r;
}

static void ctl_error_receipt(qz_t *rt, JSContext *ctx, char *correl,
                              const char *error, const char *code)
{
    JSValue r = ctl_receipt_obj(ctx, correl, 0);
    JS_SetPropertyStr(ctx, r, "error", JS_NewString(ctx, error));
    JS_SetPropertyStr(ctx, r, "code", JS_NewString(ctx, code));
    ctl_send_receipt(rt, ctx, r);
}

/* Timeout receipt: the entry was already removed in claim/reap, so the return
 * direction and endpoint sink are passed in. */
static void ctl_timeout_receipt(qz_t *rt, JSContext *ctx, const char *correl,
                                int32_t reply_dir, void *sink)
{
    char *dup = correl ? strdup(correl) : NULL;
    JSValue r = ctl_receipt_obj(ctx, dup, 0);
    JS_SetPropertyStr(ctx, r, "error", JS_NewString(ctx, "timeout"));
    JS_SetPropertyStr(ctx, r, "code", JS_NewString(ctx, "TIMEOUT"));
    ctl_emit_obj(rt, ctx, r, reply_dir, sink);
}

/* ── Receipt table operations ── */
void qz_ctl_register(qz_t *rt, const char *correl, uint64_t deadline_ns,
                       int32_t reply_dir, void *sink)
{
    struct qz_ctl_recept_s *r =
        (struct qz_ctl_recept_s *)calloc(1, sizeof *r);
    if (!r) return;             /* OOM: no entry, the initiator relies on its timeout (§6) */
    r->correl = strdup(correl ? correl : "");
    if (!r->correl) { free(r); return; }
    r->deadline_ns = deadline_ns;
    r->reply_dir = reply_dir;
    r->sink = sink;
    uv_mutex_lock(&rt->ctl_lock);
    r->next = rt->ctl_pending;
    rt->ctl_pending = r;
    uv_mutex_unlock(&rt->ctl_lock);
}

/* CTL-2: when an endpoint connection closes, clear its outstanding receipt entries
 * (guards against a dangling sink). */
void qz_ctl_conn_drop(qz_t *rt, void *conn)
{
    if (!rt || !conn) return;
    uv_mutex_lock(&rt->ctl_lock);
    struct qz_ctl_recept_s **pp = &rt->ctl_pending;
    while (*pp) {
        if ((*pp)->sink == conn) {
            struct qz_ctl_recept_s *r = *pp;
            *pp = r->next;
            free(r->correl);
            free(r);
        } else {
            pp = &(*pp)->next;
        }
    }
    uv_mutex_unlock(&rt->ctl_lock);
}

static void ctl_unregister(qz_t *rt, const char *correl)
{
    /* Reclaim the just-registered entry when push fails (§6: enqueue failure → no entry in the table). */
    if (!correl) return;
    uv_mutex_lock(&rt->ctl_lock);
    struct qz_ctl_recept_s **pp = &rt->ctl_pending;
    while (*pp) {
        if (strcmp((*pp)->correl, correl) == 0) {
            struct qz_ctl_recept_s *r = *pp;
            *pp = r->next;
            uv_mutex_unlock(&rt->ctl_lock);
            free(r->correl);
            free(r);
            return;
        }
        pp = &(*pp)->next;
    }
    uv_mutex_unlock(&rt->ctl_lock);
}

/* Verify before dispatch (fail-closed, §1.3): found and not expired → allow (1);
 * found but expired → remove + TIMEOUT receipt (0, the command is voided and never
 * runs late); not found (already reaped / never registered) → 0 (TIMEOUT already
 * sent by reap, skip silently). */
static int ctl_claim(qz_t *rt, const char *correl)
{
    if (!correl) return 1;      /* no correl: nothing to verify, allow (the receipt could not be paired anyway) */
    uint64_t now = uv_hrtime();
    struct qz_ctl_recept_s *dead = NULL;
    int live = 0;
    uv_mutex_lock(&rt->ctl_lock);
    struct qz_ctl_recept_s **pp = &rt->ctl_pending;
    while (*pp) {
        if (strcmp((*pp)->correl, correl) == 0) {
            if ((*pp)->deadline_ns > now) {
                live = 1;
            } else {
                dead = *pp;
                *pp = dead->next;
            }
            break;
        }
        pp = &(*pp)->next;
    }
    uv_mutex_unlock(&rt->ctl_lock);
    if (dead) {
        JSContext *ctx = qz_get_active_jsctx(rt);
        if (ctx) ctl_timeout_receipt(rt, ctx, dead->correl, dead->reply_dir,
                                    dead->sink);
        free(dead->correl);
        free(dead);
    }
    return live;
}
/* Command top-level field extraction (producer/routing paths, no JSContext; uses the
 * vendored cJSON). buf must be NUL-terminated. Missing fields stay NULL/default;
 * when target_out is non-NULL, "target" is extracted (the CTL-1 addressing field,
 * default 1 = the receiver itself). */
static void ctl_extract(const char *buf, char **op_out, char **correl_out,
                        int *timeout_ms_out, int32_t *target_out)
{
    cJSON *j = cJSON_Parse(buf);
    if (!j) return;
    const cJSON *opv = cJSON_GetObjectItemCaseSensitive(j, "op");
    const cJSON *correlv = cJSON_GetObjectItemCaseSensitive(j, "correl");
    const cJSON *tmv = cJSON_GetObjectItemCaseSensitive(j, "timeout_ms");
    const cJSON *tgv = cJSON_GetObjectItemCaseSensitive(j, "target");
    if (op_out && cJSON_IsString(opv) && opv->valuestring)
        *op_out = strdup(opv->valuestring);
    if (correl_out && cJSON_IsString(correlv) && correlv->valuestring)
        *correl_out = strdup(correlv->valuestring);
    if (timeout_ms_out && cJSON_IsNumber(tmv))
        *timeout_ms_out = tmv->valueint;
    if (target_out && cJSON_IsNumber(tgv))
        *target_out = (int32_t)tgv->valueint;
    cJSON_Delete(j);
}

/* §8.2/CTL-1 extension: the command JSON may carry "target_path" (a root-relative
 * path chain whose elements are slot ids allocated by each level's parent). Returns
 * the element count (0 = field absent → fall back to the old int32 single-hop
 * relative semantics, flat topologies unchanged). The router already parses JSON
 * (for receipt detection), so the same ruling is reused here. */
static int ctl_extract_path(const uint8_t *payload, uint32_t len,
                            int32_t *out, int cap)
{
    if (!payload || len == 0 || len > 65536u) return 0;
    char *buf = (char *)malloc((size_t)len + 1);
    if (!buf) return 0;
    memcpy(buf, payload, len);
    buf[len] = '\0';
    int n = 0;
    cJSON *j = cJSON_Parse(buf);
    if (j) {
        cJSON *tp = cJSON_GetObjectItemCaseSensitive(j, "target_path");
        if (cJSON_IsArray(tp)) {
            cJSON *e = NULL;
            cJSON_ArrayForEach(e, tp) {
                if (n >= cap) break;
                if (cJSON_IsNumber(e)) out[n++] = (int32_t)e->valuedouble;
            }
        }
        cJSON_Delete(j);
    }
    free(buf);
    return n;
}

int32_t qz_ctl_cmd_target(const char *json, size_t len)
{
    QZ_UNUSED(len);
    int32_t target = 1;         /* default: the receiver itself (QZ_IPC_MAIN_ID) */
    if (!json) return target;
    ctl_extract(json, NULL, NULL, NULL, &target);
    /* With target_path, this hop's envelope target = the path's first element (the
     * root's direct child slot); later hops are rewritten by qz_control_route
     * according to each node's own depth. */
    {
        int32_t p[QZ_SELF_PATH_MAX];
        int pn = ctl_extract_path((const uint8_t *)json, (uint32_t)len, p,
                                  QZ_SELF_PATH_MAX);
        if (pn > 0) return p[0];
    }
    return target;
}

/* The rejection verdict shared by the two producer entries (qz_control_sink /
 * qz_control_endpoint_cmd).
 *
 * Why it was factored out: the two entries used to each have their own copy, and
 * in the **opposite order** -- sink did "reserved namespace → correl", the
 * endpoint did "correl → reserved namespace". The same bytes (no correl and a
 * reserved key) were reported as "reserved namespace" at sink and "missing correl"
 * at the endpoint, while both comments said "the two places must stay in sync".
 * The order must be shared too: same criteria in a different order still forks the
 * diagnostics.
 *
 * The order is fixed as "reserved namespace → correl": reserved namespace is a
 * **contract-level** problem (this command should never enter the channel layer as
 * a user command), correl is an **accounting-level** problem. Ask the contract
 * first, then the accounting. */
/* Return codes shared by qz_control_sink / qz_control_endpoint_cmd. The public API
 * (qz_control) normalizes every non-zero to -1, so these are purely internal
 * conventions; the endpoint uses them to decide whether to send a frame.
 *   CTL_RC_ENQUEUE_FAILED  the command could not be enqueued ⇒ no receipt will come,
 *                          the client must be told right away
 *   CTL_RC_FORWARD_DONE    forwarding failed, but the NOT_FOUND receipt was already
 *                          written by this function, the endpoint must not write another
 * Other -2/-3 codes: see the contract comment in base/qz_rt.h. */
#define CTL_RC_ENQUEUE_FAILED  -4
#define CTL_RC_FORWARD_DONE    -5

typedef enum {
    CTL_ACCEPT = 0,
    CTL_REJECT_NO_CORREL,
    CTL_REJECT_RESERVED
} ctl_verdict_t;

static ctl_verdict_t ctl_check_accept(const uint8_t *bytes, size_t len,
                                      const char *correl, int is_interrupt)
{
    int sys_val = 0;
    if (qz_ipc_ctl_classify(bytes, (uint32_t)len, &sys_val) != QZ_IPC_CTL_NONE)
        return CTL_REJECT_RESERVED;
    /* interrupt is exempt from correl: it is the only command that does not depend
     * on receipt pairing (it is enqueued only for the receipt), see the explanation
     * in qz_control_sink. */
    if ((!correl || !correl[0]) && !is_interrupt)
        return CTL_REJECT_NO_CORREL;
    return CTL_ACCEPT;
}

/* Verdict → internal return code. The endpoint picks the frame to send from the code
 * (see the contract comment in base/qz_rt.h). */
static int ctl_verdict_to_code(ctl_verdict_t v)
{
    switch (v) {
    case CTL_REJECT_NO_CORREL: return -2;
    case CTL_REJECT_RESERVED:  return -3;
    default:                   return 0;
    }
}

int qz_control(qz_t *rt, const char *bytes, size_t len)
{
    /* Public contract: non-zero means failure, always -1. The internal sink uses
     * -2/-3 to distinguish the two rejections (the endpoint replies with different
     * frames accordingly); that is an **internal** convention and must not leak
     * through the public API -- hosts testing success with `== -1` would suddenly
     * see -2/-3. */
    int rc = qz_control_sink(rt, bytes, len, NULL);
    return rc == 0 ? 0 : -1;
}

int qz_control_sink(qz_t *rt, const char *bytes, size_t len, void *sink)
{
    if (!rt || rt->magic != QZ_MAGIC || !bytes)
        return -1;
    /* OFF: the control plane always rejects (§4.1, the default setting). */
    if (rt->config.control_plane == QZ_CONTROL_OFF)
        return -1;
    /* The extractor scans for a NUL terminator, but the API contract only guarantees
     * (bytes, len) -- copy first and append NUL (msgq copies internally anyway, so
     * this is one extra short-lived copy). */
    char *buf = (char *)malloc(len + 1);
    if (!buf) return -1;
    memcpy(buf, bytes, len);
    buf[len] = '\0';

    int timeout_ms = 5000;
    char *op = NULL, *correl = NULL;
    ctl_extract(buf, &op, &correl, &timeout_ms, NULL);

    int is_interrupt = op && strcmp(op, "interrupt") == 0;

    /* The numeric "qzjs" key is the namespace reserved for channel-layer system
     * CONTROL -- qz_ipc_ctl_classify uses it to separate ready/idle/shutdown/ping/
     * pong/pfail and unknown system messages from user commands, which rt_main
     * consumes in place, without routing or entering JS. A user command carrying
     * this key would simply vanish silently: no receipt, no error, no way to tell
     * what happened. Rather than leave a black hole, reject it explicitly at the
     * entry (§5.3 no silent degradation: failures must be diagnosable). The
     * criterion has the same source as classify, is not re-invented here, and is
     * not written twice by this entry and the endpoint -- see ctl_check_accept. */
    ctl_verdict_t verdict =
        ctl_check_accept((const uint8_t *)bytes, len, correl, is_interrupt);
    if (verdict != CTL_ACCEPT) {
        int code = ctl_verdict_to_code(verdict);
        free(op);
        free(correl);
        free(buf);
        return code;
    }
    /* interrupt: effective the moment it is posted -- the atomic flag is set on the
     * producer thread (§1.1, the only exception). The command message is enqueued
     * **only** for the correl receipt, so interrupt is the only command that does
     * not depend on correl: without one it has already taken effect (the verdict
     * exempts it from the correl requirement) and it still goes through enqueue and
     * registration below; an unpaired receipt is harmless -- nobody waits for it.
     *
     * Setting the flag after the verdict is safe because the verdict lets
     * interrupt's missing correl through; earlier this was "guard before set", so an
     * interrupt without correl could not even set the atomic flag -- a silent break
     * of the public API, and interrupt is exactly the command that should least be
     * held back by a missing correl. Right after setting, we stop if there is no
     * correl. */
    if (is_interrupt)
        __atomic_store_n(&rt->ctl_interrupt, 1, __ATOMIC_RELEASE);

    /* interrupt without correl: the effect is achieved (flag set) and without a
     * correl there is no receipt to pair -- **stop here**, no registration, no enqueue.
     *
     * This step is not optional. If we kept going after allowing it:
     *   qz_ctl_register(rt, NULL, …) → r->correl = strdup(""), registering an
     *   empty-key entry; after enqueue, dispatch takes the interrupt branch →
     *   ctl_claim(rt, NULL) whose first line is `if (!correl) return 1` (never looks
     *   at the table) → it still produces a correl="" receipt into the host mailbox,
     *   and nobody can ever claim that empty-key entry, so it waits for the timeout.
     * That is exactly the orphan receipt the "correl required" guard was meant to
     * eliminate -- my first version exempted interrupt by moving the guard after the
     * flag set without stopping here, which brought it back. ctl_local_command, the
     * choke point, was always right (it frees and returns 0 too); only this entry
     * missed it. */
    if (is_interrupt && (!correl || !correl[0])) {
        free(op);
        free(correl);
        free(buf);
        return 0;
    }

    /* Registration precedes enqueue (§1.2): dispatch is guaranteed to find the
     * entry. This command's receipt is produced in this process (in-process dispatch
     * or a local mailbox receipt) → reply_dir = -1. */
    uint64_t deadline = uv_hrtime() + (uint64_t)timeout_ms * 1000000ULL;
    qz_ctl_register(rt, correl, deadline, -1, sink);

    /* ISOLATED host: after enqueue, host_wake_cb wraps it in a CONTROL envelope and
     * sends it to the main RT (target from the command's "target" field); THREAD:
     * qz_wake_cb dispatches it in place. */
    int rc = qz_msg_push(rt, buf, len, QZ_MSG_SRC_HOST,
                           QZ_MSG_FLAG_CONTROL);
    free(buf);
    if (rc != 0) {
        ctl_unregister(rt, correl);   /* §6: enqueue failure → no entry in the table */
        free(op);
        free(correl);
        return -1;
    }
    uv_async_send(&rt->wake);   /* wakeup decoupled from the container (M-P7) */
    free(op);
    free(correl);
    return 0;
}

/* ── CTL-1: tree routing of envelope CONTROL commands (§2.2 / multi-process §4.3, §7.2) ──
 *
 * Hop-by-hop relative addressing: target is interpreted relative to the node
 * currently holding the envelope -- equal to the local slot id means local (into
 * msgq with flags=CONTROL); 0/1 is toward the root (up); >1 is a local child slot
 * (down). source carries the return direction and is unchanged by forwarding (only
 * target is rewritten hop by hop). */

qz_ctl_route_t qz_ctl_route_decide(int32_t local_id, int32_t target)
{
    if (target == local_id) return QZ_CTL_ROUTE_LOCAL;
    if (target == 0 || target == 1) return QZ_CTL_ROUTE_UP;
    if (target > 1) return QZ_CTL_ROUTE_DOWN;
    return QZ_CTL_ROUTE_DROP;     /* target < 0: no such address */
}

/* Execute one command locally: register the receipt entry (return = reply_dir
 * envelope direction / sink endpoint connection) → push into msgq
 * (flags=CONTROL) for dispatch. interrupt sets the atomic flag before enqueue
 * (§3.9: effective the moment it is posted). */
static int ctl_local_command(qz_t *rt, const uint8_t *payload, uint32_t len,
                             int32_t reply_dir, void *sink)
{
    char *buf = (char *)malloc((size_t)len + 1);
    if (!buf) return -1;
    memcpy(buf, payload, len);
    buf[len] = '\0';
    int timeout_ms = 5000;
    char *op = NULL, *correl = NULL;
    ctl_extract(buf, &op, &correl, &timeout_ms, NULL);

    int is_interrupt = op && strcmp(op, "interrupt") == 0;
    if (is_interrupt)
        __atomic_store_n(&rt->ctl_interrupt, 1, __ATOMIC_RELEASE);

    /* The correl-required check lives here (the choke point), not once per
     * producer entry. ctl_local_command is where qz_control_route lands on a local
     * target; both producer entries (qz_control_sink / qz_control_endpoint_cmd)
     * converge here, and the wire path (rt_main → qz_control_route → this function)
     * passes through too. Blocking only at the two upstream entries would still let
     * wire frames create orphan correl="" receipts -- exactly what this guard is
     * for.
     * interrupt is the exception, see the same comment in qz_control_sink. */
    if (!correl || !correl[0]) {
        free(buf);
        free(op);
        free(correl);
        return is_interrupt ? 0 : -1;
    }
    uint64_t deadline = uv_hrtime() + (uint64_t)timeout_ms * 1000000ULL;
    qz_ctl_register(rt, correl, deadline, reply_dir, sink);
    int rc = qz_msg_push(rt, buf, (size_t)len, QZ_MSG_SRC_HOST,
                           QZ_MSG_FLAG_CONTROL);
    free(buf);
    if (rc != 0) ctl_unregister(rt, correl);
    else uv_async_send(&rt->wake);   /* wakeup decoupled from the container (M-P7) */
    free(op);
    free(correl);
    /* Enqueue failure needs its **own** code: it is a completely different fault
     * from "invalid argument / missing correl" -- the command never entered the
     * queue and no receipt will ever come, so the caller must be able to tell the
     * client "it failed" instead of letting it wait for the timeout. Previously
     * both causes were squashed into -1 and the endpoint's mapping could no longer
     * tell them apart, so it went silent (the very contradiction that forwarding
     * failure returns NOT_FOUND in this function while enqueue failure says
     * nothing). */
    return rc == 0 ? 0 : CTL_RC_ENQUEUE_FAILED;
}

/* Forward one CONTROL envelope hop by hop: target>1 goes down to a local child
 * slot, otherwise up; source is preserved (it carries the return direction) and
 * the payload bytes are passed through verbatim. */
static int ctl_forward(qz_t *rt, int32_t source, int32_t target,
                       const uint8_t *payload, uint32_t len)
{
#ifndef QZ_USE_MOCK_LIBUV
    if (target > 1) {
        for (int i = 0; i < QZ_MAX_PROC_HANDLES; i++) {
            qz_proc_handle_t *h = &rt->proc_handles[i];
            if (h->live && h->proc && h->proc->id == target) {
                qz_proc_post(h->proc, source, target,
                               IPC_ENV_KIND_CONTROL, 0,
                               payload, len);
                return 0;
            }
        }
        return -1;              /* no matching child slot */
    }
    qz_ipc_child_emit(source, target, IPC_ENV_KIND_CONTROL, 0,
                        payload, len);
    return 0;
#else
    QZ_UNUSED(rt); QZ_UNUSED(source); QZ_UNUSED(target);
    QZ_UNUSED(payload); QZ_UNUSED(len);
    return -1;
#endif
}

/* Receipt detection: top-level "ctl":true in the payload (command JSON uses
 * op/correl/…, the fields do not overlap). */
static int ctl_is_receipt(const uint8_t *payload, uint32_t len)
{
    char buf[512];
    if (len == 0 || len >= sizeof buf) return 0;
    memcpy(buf, payload, len);
    buf[len] = '\0';
    cJSON *j = cJSON_Parse(buf);
    if (!j) return 0;
    int is = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j, "ctl"));
    cJSON_Delete(j);
    return is;
}

int qz_ctl_deliver_receipt(qz_t *rt, const uint8_t *payload, uint32_t len)
{
    if (!rt || !payload) return -1;
    char *buf = (char *)malloc((size_t)len + 1);
    if (!buf) return -1;
    memcpy(buf, payload, len);
    buf[len] = '\0';
    char *correl = NULL;
    ctl_extract(buf, NULL, &correl, NULL, NULL);

    void *sink = NULL;
    int32_t dir = ctl_take_reply(rt, correl, &sink);
    if (sink) {
        qz_ctl_conn_write(sink, buf, len);          /* endpoint controller */
    } else if (dir >= 0) {
        ctl_emit_remote(rt, dir, payload, len);       /* keep going up the tree */
    } else {
        qz_post_to_host(rt, buf, len);               /* outbound funnel (M-P7) */
    }
    free(correl);
    free(buf);
    return 0;
}

int qz_control_route(qz_t *rt, int32_t local_id, int32_t source,
                       int32_t target, const uint8_t *payload, uint32_t len)
{
    if (!rt || rt->magic != QZ_MAGIC || !payload) return -1;
    /* OFF: inbound envelope CONTROL commands are dropped immediately (§4.1).
     * System-level CONTROL (handshake/idle/shutdown) is split off by the caller
     * beforehand and is unaffected by this setting. */
    if (rt->config.control_plane == QZ_CONTROL_OFF) return -1;
    /* §8.2 path chain addressing (an extension of CTL-1 single-hop relative): when
     * the command JSON carries target_path, the delivery direction is decided by
     * "this node's depth + prefix comparison" -- depth == path length and prefix
     * matches → the destination is this node; this node is a strict ancestor of the
     * destination → send down to the slot at this level in the path (the envelope
     * target is rewritten to that slot, not to this level's child); otherwise send up
     * (an ancestor decides again).
     * No target_path → the old int32 single-hop relative semantics below (zero
     * change for flat topologies). */
    {
        int32_t p[QZ_SELF_PATH_MAX];
        int pn = ctl_extract_path(payload, len, p, QZ_SELF_PATH_MAX);
        if (pn > 0) {
            int d = (int)rt->self_path_len;
            int on_path = (d <= pn);
            for (int i = 0; on_path && i < d; i++)
                if ((int32_t)rt->self_path[i] != p[i]) on_path = 0;
            if (on_path && d == pn) {
                if (ctl_is_receipt(payload, len))
                    return qz_ctl_deliver_receipt(rt, payload, len);
                return ctl_local_command(rt, payload, len, source, NULL);
            }
            if (on_path)
                return ctl_forward(rt, source, p[d], payload, len);
            return ctl_forward(rt, source, QZ_IPC_MAIN_ID, payload, len);
        }
    }

    switch (qz_ctl_route_decide(local_id, target)) {
    case QZ_CTL_ROUTE_LOCAL:
        /* A local hit may be a "command" (to execute) or a "receipt" (returning along the tree). */
        if (ctl_is_receipt(payload, len))
            return qz_ctl_deliver_receipt(rt, payload, len);
        return ctl_local_command(rt, payload, len, source, NULL);
    case QZ_CTL_ROUTE_UP:
    case QZ_CTL_ROUTE_DOWN:
        return ctl_forward(rt, source, target, payload, len);
    case QZ_CTL_ROUTE_DROP:
    default:
        return -1;
    }
}

int qz_control_endpoint_cmd(qz_t *rt, const char *bytes, size_t len,
                              void *sink, char **correl_out)
{
    /* correl_out (may be NULL): on successful extraction, a strdup'd copy of the
     * correl, freed by the caller; NULL if there is none. The endpoint needs it to
     * echo correl in -3 reject frames -- the protocol itself pairs receipts back to
     * the same connection by correl, and -3's command **does have** a correl
     * (validated non-empty first, then the reserved namespace is checked), so a
     * receipt frame without correl would be useless to the client. */
    if (correl_out) *correl_out = NULL;
    if (!rt || rt->magic != QZ_MAGIC || !bytes) return -1;
    if (rt->config.control_plane != QZ_CONTROL_LOCAL) return -1;

    char *buf = (char *)malloc(len + 1);
    if (!buf) return -1;
    memcpy(buf, bytes, len);
    buf[len] = '\0';
    int32_t target = 1;
    int timeout_ms = 5000;
    char *op = NULL, *correl = NULL;
    /* op must be extracted too: interrupt is the only command that does not depend
     * on correl (the command is enqueued only for the receipt), so judging correl
     * requires knowing what op is. This path used to pass NULL, at the cost of the
     * endpoint's correl guard also rejecting interrupt without correl -- the
     * interrupt exemption at the choke point never got a chance to apply (probe
     * test/probe_ctl_reject_frames.c item 4 caught it). Once op is extracted it must
     * be freed on every return. */
    ctl_extract(buf, &op, &correl, &timeout_ms, &target);
    int is_interrupt = op && strcmp(op, "interrupt") == 0;
    if (correl_out && correl && correl[0]) {
        *correl_out = strdup(correl);
        /* If the copy fails, treat it as absent: a receipt frame missing one field
         * is far better than losing the whole frame. */
    }

    /* The verdict **shares** ctl_check_accept with qz_control_sink -- order included.
     *
     * Why share it: the endpoint is the producer entry of the local control plane
     * (ctl client), going the "receipt written back to this connection" way, but the
     * command itself also enters the main RT as a CONTROL envelope and would also be
     * swallowed in place by rt_main's classify as a system message. Blocking only one
     * entry leaves a security hole where behavior depends on how you call it: rejected
     * from qz_control, silently swallowed from the endpoint.
     * Earlier both entries had their own copy, in the **opposite order**: sink did
     * "reserved namespace → correl", the endpoint "correl → reserved namespace". The
     * same bytes (no correl and a reserved key) were reported as "reserved namespace"
     * at sink and "missing correl" at the endpoint -- same criteria, different order,
     * diagnostics still forked, while both comments said "the two must stay in sync".
     * The gtest both_entries_agree_on_verdict_order is the regression lock for this.
     *
     * Why interrupt is exempt from correl: see the passage in sink.
     *
     * The two rejections use **dedicated** return codes (-2 missing correl / -3
     * reserved namespace) so the endpoint can reply with different error frames.
     * They must be dedicated: ctl_forward in the path-forward step below also returns
     * -1 for "no such slot", which is not a rejection (this function already replied
     * NOT_FOUND itself), and if the endpoint treated "non-zero = rejected" it would
     * send an extra misleading error frame. */
    {
        ctl_verdict_t verdict =
            ctl_check_accept((const uint8_t *)bytes, len, correl, is_interrupt);
        if (verdict != CTL_ACCEPT) {
            free(buf);
            free(op);
            free(correl);
            return ctl_verdict_to_code(verdict);
        }
    }

    /* §8.2 path chain addressing: target_path points to a grandchild or deeper
     * (this node's depth 0 = root) → register the receipt (sink connection), then
     * send down along the path's first element; when the receipt comes back along
     * the tree it is matched by correl to find sink and written back. */
    {
        int32_t p[QZ_SELF_PATH_MAX];
        int pn = ctl_extract_path((const uint8_t *)bytes, (uint32_t)len, p,
                                  QZ_SELF_PATH_MAX);
        if (pn > (int)rt->self_path_len) {
            uint64_t dl = uv_hrtime() + (uint64_t)timeout_ms * 1000000ULL;
            int rc;
            qz_ctl_register(rt, correl, dl, -1, sink);
            rc = ctl_forward(rt, qz_ctl_local_id(rt),
                             p[rt->self_path_len], (const uint8_t *)bytes,
                             (uint32_t)len);
            /* This early return used to free neither buf nor correl -- the nested
             * e2e `ctl --target-path` leaked two objects per call. It went
             * unreported not because there was no leak but because the host process
             * was killed by SIGTERM: LSan only runs its checks in the atexit of a
             * normal exit, and dying on a signal produces no report at all.
             * "The test didn't report it" does not mean "there is no leak". */
            if (rc != 0) {
                /* On forward failure we **must** unregister the receipt entry on
                 * the spot and reply NOT_FOUND. This early return used to just
                 * return rc: the entry stayed in the table (no ctl_unregister, no
                 * qz_ctl_conn_drop triggered) until the timeout reap reclaimed it,
                 * and the client got no receipt at all, only its own timeout --
                 * exactly the silent failure this batch of changes claims to
                 * eliminate, just through a different entry. Measured with a probe:
                 * a target_path to a nonexistent slot yielded a TIMEOUT after 5s,
                 * not NOT_FOUND.
                 * Consistent with the non-path remote branch below (the NOT_FOUND
                 * section). */
                ctl_unregister(rt, correl);
                char err[192];
                int n = snprintf(err, sizeof err,
                                 "{\"ctl\":true,\"correl\":\"%s\",\"ok\":false,"
                                 "\"error\":\"no such target on path\","
                                 "\"code\":\"NOT_FOUND\"}",
                                 correl ? correl : "");
                if (n > 0 && (size_t)n < sizeof err)
                    qz_ctl_conn_write(sink, err, (size_t)n);
            }
            free(buf);
            free(op);
            free(correl);
            /* The NOT_FOUND frame was already written by this function; the
             * endpoint must not write another one for this code. */
            return rc == 0 ? 0 : CTL_RC_FORWARD_DONE;
        }
    }
    free(buf);

    int32_t local = qz_ctl_local_id(rt);
    int rc;
    if (target == local) {
        rc = ctl_local_command(rt, (const uint8_t *)bytes, (uint32_t)len,
                               -1, sink);
    } else {
        /* Remote target: the entry stays on this node -- when the receipt comes
         * back along the tree (target == local) it is matched by correl to find
         * sink and written back to that connection. */
        uint64_t deadline = uv_hrtime() + (uint64_t)timeout_ms * 1000000ULL;
        qz_ctl_register(rt, correl, deadline, -1, sink);
        rc = ctl_forward(rt, local, target, (const uint8_t *)bytes,
                         (uint32_t)len);
        if (rc != 0) {
            /* No matching child slot: fail-closed but never leave it unanswered
             * (§1.2 "a receipt or a TIMEOUT, one of the two") -- reply NOT_FOUND
             * immediately. correl is by convention a simple id. */
            ctl_unregister(rt, correl);
            char err[192];
            int n = snprintf(err, sizeof err,
                             "{\"ctl\":true,\"correl\":\"%s\",\"ok\":false,"
                             "\"error\":\"no such target\","
                             "\"code\":\"NOT_FOUND\"}",
                             correl ? correl : "");
            if (n > 0 && (size_t)n < sizeof err)
                qz_ctl_conn_write(sink, err, (size_t)n);
        }
    }
    free(op);
    free(correl);
    if (rc == 0) return 0;
    /* Both remote forwarding branches (§8.2's path early return, and the non-path
     * remote target here) write the NOT_FOUND frame themselves and ctl_unregister
     * locally, so externally we **always** report CTL_RC_FORWARD_DONE (-5), and the
     * endpoint sends no second frame when it sees it.
     *
     * This used to be `return rc`, and ctl_forward returns -1 for "no such slot" --
     * so the endpoint's fallback branch (`else if (r != 0)`) would **send another
     * INTERNAL frame**, and the client got two frames for the same command. The
     * contract table says -5 means "forward failed, NOT_FOUND already written", but
     * only the path branch actually honored it. The probe only tested target_path,
     * so it missed this. */
    if (target != local) return CTL_RC_FORWARD_DONE;
    /* Local landing: pass ctl_local_command's CTL_RC_ENQUEUE_FAILED through as is,
     * so the endpoint replies with an INTERNAL frame (an enqueue failure produces no
     * receipt; saying nothing would leave the client waiting for its timeout). */
    return rc;
}
void qz_ctl_reap_timeouts(qz_t *rt)
{
    uint64_t now = uv_hrtime();
    struct qz_ctl_recept_s *dead = NULL;
    struct qz_ctl_recept_s **dead_tail = &dead;

    uv_mutex_lock(&rt->ctl_lock);
    struct qz_ctl_recept_s **pp = &rt->ctl_pending;
    while (*pp) {
        if ((*pp)->deadline_ns <= now) {
            struct qz_ctl_recept_s *r = *pp;
            *pp = r->next;           /* unlink */
            *dead_tail = r;           /* append to dead chain */
            dead_tail = &r->next;
        } else {
            pp = &(*pp)->next;
        }
    }
    uv_mutex_unlock(&rt->ctl_lock);

    if (!dead) return;
    JSContext *ctx = qz_get_active_jsctx(rt);
    while (dead) {
        struct qz_ctl_recept_s *r = dead;
        dead = r->next;
        if (ctx) ctl_timeout_receipt(rt, ctx, r->correl, r->reply_dir, r->sink);
        free(r->correl);
        free(r);
    }
}

void qz_ctl_teardown(qz_t *rt)
{
    /* Free all outstanding receipt entries (no receipt sent -- the initiator relies on
     * its own timeout) + destroy the lock. */
    struct qz_ctl_recept_s *r = rt->ctl_pending;
    while (r) {
        struct qz_ctl_recept_s *next = r->next;
        free(r->correl);
        free(r);
        r = next;
    }
    rt->ctl_pending = NULL;
    uv_mutex_destroy(&rt->ctl_lock);
}

/* ── Interrupt handler (QuickJS callback) ── */

int qz_ctl_interrupt_handler(JSContext *ctx, void *opaque)
{
    (void)ctx;
    qz_t *rt = (qz_t *)opaque;
    if (__atomic_load_n(&rt->ctl_interrupt, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&rt->ctl_interrupt, 0, __ATOMIC_RELEASE);
        return 1;              /* non-zero → JS_ThrowInterrupted（uncatchable） */
    }
    return 0;
}


/* ── Dispatch (qzjs thread exclusive, wake safepoint) ── */

/* Target ctx: cmd.ctx_id absent → active ctx; given but nonexistent → NULL (NOT_FOUND). */
static qz_ctx_t *ctl_target_ctx(qz_t *rt, JSContext *pctx, JSValue cmd)
{
    JSValue cid = JS_GetPropertyStr(pctx, cmd, "ctx_id");
    int has = !(JS_IsUndefined(cid) || JS_IsNull(cid));
    int id = -1;
    if (has && JS_ToInt32(pctx, &id, cid) < 0) id = -1;
    JS_FreeValue(pctx, cid);
    if (!has || id < 0) return qz_get_active_ctx(rt);
    return qz_get_ctx_by_id(rt, id);
}

static void ctl_eval(qz_t *rt, JSContext *rcpt_ctx, JSValue cmd, char *correl)
{
    qz_ctx_t *target = ctl_target_ctx(rt, rcpt_ctx, cmd);
    if (!target || !target->jsctx) {
        ctl_error_receipt(rt, rcpt_ctx, correl, "no such context", "NOT_FOUND");
        return;
    }
    JSContext *ctx = target->jsctx;

    JSValue script = JS_GetPropertyStr(rcpt_ctx, cmd, "script");
    const char *code = JS_ToCString(rcpt_ctx, script);
    JS_FreeValue(rcpt_ctx, script);
    if (!code) {
        ctl_error_receipt(rt, rcpt_ctx, correl, "script must be a string",
                          "INVALID_ARG");
        return;
    }

    JSValue val = JS_Eval(ctx, code, strlen(code), "<control-eval>",
                          JS_EVAL_TYPE_GLOBAL);
    JS_FreeCString(rcpt_ctx, code);

    if (JS_IsException(val)) {
        JSValue exc = JS_GetException(ctx);
        JSValue r = ctl_receipt_obj(ctx, correl, 0);
        if (JS_IsUncatchableError(exc)) {
            /* §3.9: the interrupt exception is uncatchable → dedicated receipt */
            JS_SetPropertyStr(ctx, r, "error", JS_NewString(ctx, "interrupted"));
            JS_SetPropertyStr(ctx, r, "code", JS_NewString(ctx, "INTERRUPTED"));
        } else {
            const char *msg = JS_ToCString(ctx, exc);
            JS_SetPropertyStr(ctx, r, "error",
                              JS_NewString(ctx, msg ? msg : "unknown error"));
            JS_SetPropertyStr(ctx, r, "code", JS_NewString(ctx, "JS_EXCEPTION"));
            if (msg) JS_FreeCString(ctx, msg);
        }
        JS_FreeValue(ctx, exc);
        JS_FreeValue(ctx, val);
        ctl_send_receipt(rt, rcpt_ctx, r);
        return;
    }

    JSValue r = ctl_receipt_obj(ctx, correl, 1);
    JS_SetPropertyStr(ctx, r, "result", val);   /* val transferred */
    ctl_send_receipt(rt, rcpt_ctx, r);
}

static void ctl_inspect(qz_t *rt, JSContext *rcpt_ctx, JSValue cmd, char *correl)
{
    qz_ctx_t *target = ctl_target_ctx(rt, rcpt_ctx, cmd);
    if (!target || !target->jsctx) {
        ctl_error_receipt(rt, rcpt_ctx, correl, "no such context", "NOT_FOUND");
        return;
    }
    JSContext *ctx = target->jsctx;

    JSValue expr = JS_GetPropertyStr(rcpt_ctx, cmd, "expr");
    const char *code = JS_ToCString(rcpt_ctx, expr);
    JS_FreeValue(rcpt_ctx, expr);
    if (!code) {
        ctl_error_receipt(rt, rcpt_ctx, correl, "expr must be a string",
                          "INVALID_ARG");
        return;
    }

    JSValue val = JS_Eval(ctx, code, strlen(code), "<control-inspect>",
                          JS_EVAL_TYPE_GLOBAL);
    JS_FreeCString(rcpt_ctx, code);

    if (JS_IsException(val)) {
        JSValue exc = JS_GetException(ctx);
        const char *msg = JS_ToCString(ctx, exc);
        ctl_error_receipt(rt, rcpt_ctx, correl,
                          msg ? msg : "unknown error", "JS_EXCEPTION");
        if (msg) JS_FreeCString(ctx, msg);
        JS_FreeValue(ctx, exc);
        JS_FreeValue(ctx, val);
        return;
    }

    /* The expr result must be JSON-serializable (§3): otherwise INVALID_ARG */
    JSValue jsonstr = JS_JSONStringify(ctx, val, JS_UNDEFINED, JS_UNDEFINED);
    JS_FreeValue(ctx, val);
    if (JS_IsException(jsonstr) || JS_IsUndefined(jsonstr)) {
        JS_FreeValue(ctx, jsonstr);
        ctl_error_receipt(rt, rcpt_ctx, correl, "not JSON serializable",
                          "INVALID_ARG");
        return;
    }
    JSValue r = ctl_receipt_obj(ctx, correl, 1);
    JS_SetPropertyStr(ctx, r, "json", jsonstr);
    ctl_send_receipt(rt, rcpt_ctx, r);
}

/* op:"context" -- host-addressable multi-context management (for per-document
 * realms).
 *
 * Why it exists: qzjs's existing model is "the host only sees the main context";
 * child contexts are created by JS via qzContext.spawn, and qz_ctx_spawn switches
 * active back to main once done -- the host can never get a realm it can keep
 * pointing op:eval/inspect at. Browser semantics say **one document = one fresh
 * global environment**, and the host (tinybrowser) needs a clean realm per document
 * with all later evaluations pointed at it; this group of ops is that entry.
 *
 * action:
 *   new      → create a brand-new context (via qz_ctx_create: injects the qzjs
 *              polyfill, and also runs the host initial_bytecode when
 *              config.per_context_bytecode), **without changing active** (keeps "the
 *              host only sees main", so commands without ctx_id are unaffected);
 *              the receipt carries the new context's id.
 *   destroy  → destroy the given context (id required; active cannot destroy itself
 *              → BUSY).
 *   select   → switch active to the given context (for old paths without ctx_id;
 *              optional).
 *   active   → receipt with the current active id.
 *
 * Combined with op:"eval"/"inspect" via ctx_id: once the host has created a document
 * context, later eval/inspect with ctx_id=<id> land in that realm. */
static void ctl_context(qz_t *rt, JSContext *ctx, JSValue cmd, char *correl)
{
    JSValue av = JS_GetPropertyStr(ctx, cmd, "action");
    const char *action = JS_ToCString(ctx, av);
    JS_FreeValue(ctx, av);
    if (!action) {
        ctl_error_receipt(rt, ctx, correl, "action must be a string",
                          "INVALID_ARG");
        return;
    }

    if (strcmp(action, "new") == 0) {
        int prev = rt->active_ctx_id;
        /* create_host = build the realm + boundary wiring (polyfill, extension
         * init, and the host bootstrap bytecode when per_context_bytecode). */
        qz_ctx_t *c = qz_ctx_create_host(rt, &rt->config);
        /* On successful wiring active is left on the new ctx; restore it here to keep
         * "the host only sees main" -- callers address explicitly via the receipt's
         * id + ctx_id. */
        rt->active_ctx_id = prev;
        if (!c) {
            ctl_error_receipt(rt, ctx, correl, "context create failed",
                              "GENERIC");
        } else {
            JSValue r = ctl_receipt_obj(ctx, correl, 1);
            JS_SetPropertyStr(ctx, r, "id", JS_NewInt32(ctx, c->context_id));
            ctl_send_receipt(rt, ctx, r);
        }
    } else if (strcmp(action, "destroy") == 0 ||
               strcmp(action, "select") == 0) {
        JSValue idv = JS_GetPropertyStr(ctx, cmd, "id");
        int id = -1;
        if (JS_ToInt32(ctx, &id, idv) < 0) id = -1;
        JS_FreeValue(ctx, idv);
        if (strcmp(action, "destroy") == 0) {
            int rc = qz_ctx_destroy_id(rt, id);
            if (rc != QZ_OK) {
                ctl_error_receipt(rt, ctx, correl, "context destroy failed",
                                  rc == QZ_ERR_BUSY ? "BUSY" : "NOT_FOUND");
            } else {
                ctl_send_receipt(rt, ctx, ctl_receipt_obj(ctx, correl, 1));
            }
        } else {
            if (!qz_get_ctx_by_id(rt, id)) {
                ctl_error_receipt(rt, ctx, correl, "no such context",
                                  "NOT_FOUND");
            } else {
                rt->active_ctx_id = id;
                ctl_send_receipt(rt, ctx, ctl_receipt_obj(ctx, correl, 1));
            }
        }
    } else if (strcmp(action, "active") == 0) {
        JSValue r = ctl_receipt_obj(ctx, correl, 1);
        JS_SetPropertyStr(ctx, r, "id", JS_NewInt32(ctx, rt->active_ctx_id));
        ctl_send_receipt(rt, ctx, r);
    } else {
        ctl_error_receipt(rt, ctx, correl, "unknown action", "INVALID_ARG");
    }
    JS_FreeCString(ctx, action);
}

static void ctl_metrics(qz_t *rt, JSContext *ctx, char *correl)
{
    /* Read-only atomic counters + engine memory statistics: returns immediately,
     * no safepoint dependency (§3). */
    JSMemoryUsage mem;
    JS_ComputeMemoryUsage(rt->jsrt, &mem);
    int workers = 0;
    for (int i = 0; i < QZ_MAX_WORKERS; i++)
        if (rt->workers[i]) workers++;

    JSValue r = ctl_receipt_obj(ctx, correl, 1);
    JS_SetPropertyStr(ctx, r, "heap_bytes", JS_NewInt64(ctx, mem.memory_used_size));
    JS_SetPropertyStr(ctx, r, "handle_count",
                      JS_NewInt32(ctx, rt->contexts[0] ? rt->contexts[0]->handle_count : 0));
    JS_SetPropertyStr(ctx, r, "pending_jobs",
                      JS_NewInt32(ctx, JS_IsJobPending(rt->jsrt) ? 1 : 0));
    JS_SetPropertyStr(ctx, r, "ctx_count", JS_NewInt32(ctx, rt->context_count));
    JS_SetPropertyStr(ctx, r, "worker_count", JS_NewInt32(ctx, workers));
    /* GC observation (constraints ③ ⑤): same source as the "gc" op receipt
     * (rt->gc_*). This is an instant snapshot that **changes no state** -- the host
     * does not have to run a collection just to read the counters. */
    JS_SetPropertyStr(ctx, r, "gc_runs", JS_NewInt64(ctx, (int64_t)rt->gc_runs));
    JS_SetPropertyStr(ctx, r, "gc_last_us", JS_NewInt64(ctx, (int64_t)rt->gc_last_us));
    JS_SetPropertyStr(ctx, r, "gc_total_us", JS_NewInt64(ctx, (int64_t)rt->gc_total_us));
    ctl_send_receipt(rt, ctx, r);
}

/* Control-plane "gc" op: runs one mark-sweep right here on this thread (= the JS
 * thread, and dispatch is a safepoint), the receipt carries the reclaimed amount.
 * This is an **observable** collection point -- qz_gc() only guarantees "queued to a
 * definite point", so to see how much was reclaimed you use this op (see qzjs.h).
 *
 * Reclaimed = the in/out difference of memory_used_size. Note it is **not** "all
 * bytes freed by this collection" -- JS_RunGC also collects cycles and blocks whose
 * refcount is zero but not yet freed, and the difference is the sum of both; it also
 * reads low if other allocations happened in between. Good enough as a diagnostic,
 * not for exact accounting. */
static void ctl_gc(qz_t *rt, JSContext *ctx, char *correl)
{
    JSMemoryUsage before, after;
    JS_ComputeMemoryUsage(rt->jsrt, &before);
    qz_gc_drive(rt);   /* the single entry: JS_RunGC + accounting (constraints ③ ⑤) */
    JS_ComputeMemoryUsage(rt->jsrt, &after);

    JSValue r = ctl_receipt_obj(ctx, correl, 1);
    JS_SetPropertyStr(ctx, r, "reclaimed_bytes",
                      JS_NewInt64(ctx, (int64_t)before.memory_used_size -
                                           (int64_t)after.memory_used_size));
    JS_SetPropertyStr(ctx, r, "heap_bytes",
                      JS_NewInt64(ctx, after.memory_used_size));
    /* Cumulative drive count/time (constraints ③ ⑤): gc_runs is deterministic
     * (host drives N times → N), pause time is a wall-clock diagnostic, do not
     * assert reproducibility on it. */
    JS_SetPropertyStr(ctx, r, "gc_runs", JS_NewInt64(ctx, (int64_t)rt->gc_runs));
    JS_SetPropertyStr(ctx, r, "gc_last_us", JS_NewInt64(ctx, (int64_t)rt->gc_last_us));
    JS_SetPropertyStr(ctx, r, "gc_total_us", JS_NewInt64(ctx, (int64_t)rt->gc_total_us));
    ctl_send_receipt(rt, ctx, r);
}

void qz_control_dispatch(qz_t *rt, qz_msg_t *m)
{
    /* qzjs thread exclusive. m->data is the command JSON (msgq guarantees NUL termination). */
    JSContext *ctx = qz_get_active_jsctx(rt);
    if (!ctx) return;

    /* fail-closed (§1.3): first verify the entry with the same extractor used at
     * registration -- expired commands are voided (TIMEOUT), ones already reaped are
     * skipped (the receipt was sent). */
    char *correl0 = NULL;
    {
        cJSON *j = cJSON_Parse(m->data);
        if (j) {
            const cJSON *cv = cJSON_GetObjectItemCaseSensitive(j, "correl");
            if (cJSON_IsString(cv) && cv->valuestring)
                correl0 = strdup(cv->valuestring);
            cJSON_Delete(j);
        }
    }
    if (!ctl_claim(rt, correl0)) {
        free(correl0);
        return;
    }

    JSValue cmd = JS_ParseJSON(ctx, m->data, m->len, "<control-cmd>");
    if (JS_IsException(cmd)) {
        JS_FreeValue(ctx, cmd);
        ctl_error_receipt(rt, ctx, correl0, "bad json", "BAD_REQUEST");
        return;
    }

    JSValue opv = JS_GetPropertyStr(ctx, cmd, "op");
    const char *op = JS_ToCString(ctx, opv);
    JS_FreeValue(ctx, opv);

    if (op && strcmp(op, "eval") == 0) {
        ctl_eval(rt, ctx, cmd, correl0);
        correl0 = NULL;         /* correl consumed by the receipt */
    } else if (op && strcmp(op, "inspect") == 0) {
        ctl_inspect(rt, ctx, cmd, correl0);
        correl0 = NULL;
    } else if (op && strcmp(op, "metrics") == 0) {
        ctl_metrics(rt, ctx, correl0);
        correl0 = NULL;
    } else if (op && strcmp(op, "context") == 0) {
        ctl_context(rt, ctx, cmd, correl0);
        correl0 = NULL;
    } else if (op && strcmp(op, "interrupt") == 0) {
        /* The flag was already set in qz_control (producer thread) and fires at
         * the engine's instruction boundary; only the receipt is sent here (§3.9
         * effective the moment it is posted). */
        JSValue r = ctl_receipt_obj(ctx, correl0, 1);
        correl0 = NULL;
        JS_SetPropertyStr(ctx, r, "interrupted", JS_TRUE);
        ctl_send_receipt(rt, ctx, r);
    } else if (op && strcmp(op, "gc") == 0) {
        ctl_gc(rt, ctx, correl0);
        correl0 = NULL;
    } else {
        /* Unknown op (including IDLE_SAFEPOINT ones -- CTL-0 does not execute them,
         * out of §6's scope) */
        ctl_error_receipt(rt, ctx, correl0, op ? op : "missing op",
                          "UNKNOWN_CMD");
        correl0 = NULL;
    }

    if (op) JS_FreeCString(ctx, op);
    free(correl0);
    JS_FreeValue(ctx, cmd);
}

#ifdef QZ_USE_MOCK_LIBUV
/* ── Mock stubs for the CTL-2 endpoint ──
 * The endpoint implementation (control_endpoint.c) uses uv_pipe/uv_accept/
 * SO_PEERCRED and is not compiled in mock builds; under mock the LOCAL setting
 * degrades to IN_PROC (commands still work, just no external endpoint). */
int qz_ctl_endpoint_init(qz_t *rt) { (void)rt; return -1; }
void qz_ctl_endpoint_close(qz_t *rt) { (void)rt; }
int qz_ctl_endpoint_owns(qz_t *rt, void *h) { (void)rt; (void)h; return 0; }
void qz_ctl_conn_write(void *conn, const char *json, size_t len)
{
    (void)conn; (void)json; (void)len;
}
#endif
