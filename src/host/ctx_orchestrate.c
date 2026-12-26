/*
 * qzjs Host Context Orchestration
 * Host context orchestration layer (boundary, see
 * src/qzvm/aot/IN_MODULE_DESIGN.md §5.2/§5.3):
 * boundary wire-up after the realm is built (pal / polyfill / extension init), plus
 * multi-context spawn / serialize / rebuild / destroy_id and host-side resource
 * cleanup. The bridge drives these via the polyfill qzContext;
 * the host only sees the main context.
 *
 * The VM core (qz_ctx_create/_at/_destroy/get_active_*) only builds/tears down realms
 * and registers them; this file layers boundary wire-up and orchestration on top.
 */

#include "base/qz_rt.h"
#include "qzjs/ext_textcodec.h"
#include <stdlib.h>
#include <stdio.h>

/* ================================================================
 * Host-side resource cleanup (moved from qzvm/context.c, §5.2)
 * ================================================================ */

void qz_ctx_cleanup_resources(qz_t *rt, qz_ctx_t *ctx)
{
    if (!rt || !ctx) {
        return;
    }

    /* Stop all active timers and free associated resources */
    for (int i = 0; i < ctx->handle_count; i++) {
        qz_timer_cancel(ctx, i);
    }

    ctx->handle_count = 0;
}

/* ================================================================
 * Multi-context + soft suspend/resume (Task 5)
 *
 * The host only sees the main context; spawn/suspend/resume/destroy are driven from
 * the bridge via the polyfill s qzContext. Suspend = collect the target ctx s clonable
 * globals into structured-clone bytes and write them to disk, then destroy that
 * JSContext; resume = rebuild the JSContext in the same slot + re-inject the
 * polyfill (done in qz_ctx_wire_up) + re-evaluate the script + deserialize state
 * back into globalThis. The clonability decision for (de)serialization lives on the
 * JS side (__qz_ctx_capture__ / __qz_ctx_restore__ in context.js, reusing the Task 4
 * serialization core) -- C only does the boundary conversion.
 * ================================================================ */

/* ================================================================
 * Boundary wire-up (moved from qzvm/context.c, §5.2)
 * ================================================================ */
/* Host wire-up (boundary, see IN_MODULE_DESIGN.md §5.2/§5.3): once the realm is built, load and inject
 * the polyfill, initialize the timer handle table, switch the active ctx, and call
 * the extension init hooks. On failure everything is rolled back (unregister +
 * free realm + free ctx). host/ctx_orchestrate.c exposes orchestration primitives
 * such as qz_ctx_spawn/restore on top of this. */
int qz_ctx_wire_up(qz_t *rt, qz_ctx_t *ctx)
{
    int slot = ctx->context_id;
    int prev_active = rt->active_ctx_id;
    JSValue global;

    /* Polyfill bytecode: load once per runtime (lazily at first context
     * creation) and share across all contexts — modes A/B hold a heap copy,
     * mode C hands out the compile-time const array, mode D the host hook.
     * rt->polyfill is unloaded at runtime teardown (qz_thread_teardown). */
    if (!rt->polyfill) {
        const uint8_t *data = NULL;
        size_t len = 0;
        void *owner = NULL;
        if (qz_polyfill_load(&data, &len, &owner) != 0) {
            goto fail;
        }
        rt->polyfill = data;
        rt->polyfill_len = len;
        rt->polyfill_owner = owner;
    }
    ctx->polyfill = rt->polyfill;
    ctx->polyfill_len = rt->polyfill_len;

    /* Initialize handle arrays to zero/NULL */
    for (int i = 0; i < QZ_MAX_HANDLES; i++) {
        ctx->handles[i] = NULL;
        ctx->timer_resolves[i] = JS_UNDEFINED;
        ctx->timer_cbds[i] = NULL;
    }

    rt->active_ctx_id = slot;

    /* Native TextEncoder/TextDecoder (UTF-8/UTF-16 always; non-UTF labels
     * depend on QZ_WITH_NONUTF_ENCODINGS). Installed before the polyfill so
     * the context snapshot treats them as engine globals. */
    qz_text_encoding_init(ctx->jsctx);

    /* Build the internal pal object and inject it as __native_inject__ so the
     * polyfill bytecode can reach native functions during evaluation. */
    JSValue pal_obj = qz_create_pal_object_ctx(rt, ctx);
    if (JS_IsException(pal_obj)) {
        goto fail;
    }
    global = JS_GetGlobalObject(ctx->jsctx);
    JS_SetPropertyStr(ctx->jsctx, global, "__native_inject__", pal_obj);
    JS_FreeValue(ctx->jsctx, global);

    /* Load and evaluate bytecode */
    {
        JSValue obj = JS_ReadObject(ctx->jsctx, ctx->polyfill, ctx->polyfill_len,
                                    JS_READ_OBJ_BYTECODE);
        int bc_ok = 1;
        if (JS_IsException(obj)) {
            bc_ok = 0;
        } else {
            JSValue val = JS_EvalFunction(ctx->jsctx, obj);
            if (JS_IsException(val)) {
                JS_FreeValue(ctx->jsctx, val);
                bc_ok = 0;
            } else {
                JS_FreeValue(ctx->jsctx, val);
            }
        }

        /* Remove __native_inject__ from globalThis but keep the native object
         * accessible as __native__ for extension init hooks to register
         * functions on it. The polyfill's closures reference the same
         * object, so extensions adding properties here are visible. */
        global = JS_GetGlobalObject(ctx->jsctx);
        JSAtom inject_atom = JS_NewAtom(ctx->jsctx, "__native_inject__");
        JSValue pal_ref = JS_GetProperty(ctx->jsctx, global, inject_atom);
        JS_DeleteProperty(ctx->jsctx, global, inject_atom, 0);
        JS_FreeAtom(ctx->jsctx, inject_atom);
        if (!JS_IsUndefined(pal_ref) && !JS_IsException(pal_ref)) {
            JS_SetPropertyStr(ctx->jsctx, global, "__native__", pal_ref);
        } else {
            JS_FreeValue(ctx->jsctx, pal_ref);
        }
        JS_FreeValue(ctx->jsctx, global);

        if (!bc_ok) {
            goto fail;
        }
    }

    /* Remove QuickJS built-in WebAssembly - it can parse but not execute
     * WASM, which is misleading. The wasm3 extension registers its own working
     * WebAssembly implementation in its init hook. If no WASM extension is
     * present, WebAssembly is simply unavailable. */
    {
        global = JS_GetGlobalObject(ctx->jsctx);
        JSAtom wasm_atom = JS_NewAtom(ctx->jsctx, "WebAssembly");
        JS_DeleteProperty(ctx->jsctx, global, wasm_atom, 0);
        JS_FreeAtom(ctx->jsctx, wasm_atom);
        JS_FreeValue(ctx->jsctx, global);
    }

    /* Call extension init hooks */
    if (qz_ext_init_all(rt, ctx) < 0) {
        goto fail;
    }

    /* Optional bootstrap bytecode for non-main contexts (qz_config_t.per_context_bytecode):
     * after polyfill + ext init, evaluate the host s initial_bytecode once more so
     * every "one realm per document" carries the host bootstrap. The main context
     * (slot 0) is evaluated by the startup path, so skip it here to avoid duplicates.
     * Failure = context creation failure (never silently leave a half-built realm). */
    if (slot != 0 && rt->config.per_context_bytecode && rt->config.initial_bytecode) {
        char *err = NULL;
        if (qz_eval_bytecode_internal(rt, rt->config.initial_bytecode,
                                      rt->config.initial_bytecode_len, &err) != 0) {
            fprintf(stderr, "qzjs: per-context bytecode error: %s\n", err ? err : "?");
            free(err);
            goto fail;
        }
    }

    return 0;

fail:
    /* Undo registration and free the realm */
    rt->active_ctx_id = prev_active;
    rt->contexts[slot] = NULL;
    rt->context_count--;
    qz_ctx_cleanup_resources(rt, ctx);
    JS_FreeContext(ctx->jsctx);
    free(ctx);
    return -1;
}

/* Create realm + full wire-up: the core qz_ctx_create builds and registers the realm,
 * then the boundary is wired up. Any failure rolls back (wire_up already
 * unregistered and freed the realm). */
qz_ctx_t *qz_ctx_create_host(qz_t *rt, const qz_config_t *config)
{
    qz_ctx_t *ctx = qz_ctx_create(rt, config);
    if (!ctx) {
        return NULL;
    }
    if (qz_ctx_wire_up(rt, ctx) != 0) {
        return NULL;
    }
    return ctx;
}

/* Destroy a context: boundary steps first (extension destroy hooks + handle/timer
 * cleanup), then hand the realm to the core (qz_ctx_destroy only drains jobs,
 * calls JS_FreeContext and unregisters). */
void qz_ctx_destroy_host(qz_t *rt, qz_ctx_t *ctx)
{
    if (!rt || !ctx) {
        return;
    }
    qz_ext_destroy_all(rt, ctx);
    qz_ctx_cleanup_resources(rt, ctx);
    qz_ctx_destroy(rt, ctx);
}

/* Synchronous file write (state_path). Suspend must fully persist the state before
 * the ctx can be destroyed, so no async IO here. */
static int qz_write_file(const char *path, const char *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    int ok = (fwrite(data, 1, len, f) == len) ? 0 : -1;
    if (fclose(f) != 0) ok = -1;
    return ok;
}

static int qz_read_file(const char *path, char **out, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return -1; }
    rewind(f);
    char *buf = (char *)malloc(sz ? (size_t)sz : 1);
    if (!buf) { fclose(f); return -1; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    *out = buf;
    *out_len = n;
    return 0;
}

/* Call the target ctx s __qz_ctx_restore__ to write the state bytes back into its globalThis */
static int qz_ctx_restore_bytes(qz_t *rt, qz_ctx_t *cctx,
                                  const char *data, size_t len)
{
    QZ_UNUSED(rt);
    JSContext *ctx = cctx->jsctx;
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue fn = JS_GetPropertyStr(ctx, g, "__qz_ctx_restore__");
    JS_FreeValue(ctx, g);
    if (!JS_IsFunction(ctx, fn)) {
        JS_FreeValue(ctx, fn);
        return QZ_ERR_NOT_SUPPORTED;
    }
    JSValue b = JS_NewArrayBufferCopy(ctx, (const uint8_t *)data, len);
    JSValue args[1] = { b };
    JSValue r = JS_Call(ctx, fn, JS_UNDEFINED, 1, args);
    int ok = !JS_IsException(r);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, b);
    JS_FreeValue(ctx, fn);
    return ok ? QZ_OK : QZ_ERR_GENERIC;
}

int qz_ctx_spawn(qz_t *rt, const char *init_script)
{
    qz_ctx_t *cctx = qz_ctx_create_host(rt, &rt->config);
    if (!cctx) return QZ_ERR_NO_MEMORY;
    int cid = cctx->context_id;
    /* qz_eval_internal runs on the active ctx -- switch active to the new ctx so the
     * init script lands on the child context (instead of staying on the main one). */
    rt->active_ctx_id = cid;
    if (init_script && init_script[0]) {
        char *err = NULL;
        if (qz_eval_internal(rt, init_script, &err) != 0) {
            free(err);
            qz_ctx_destroy_host(rt, cctx);
            if (rt->contexts[0]) rt->active_ctx_id = 0;
            return QZ_ERR_GENERIC;
        }
    }
    /* Restore active = main context (the host only sees the main one) */
    if (rt->contexts[0]) rt->active_ctx_id = 0;
    return cid;
}

int qz_ctx_serialize(qz_t *rt, int ctx_id, const char *state_path)
{
    if (!rt || rt->magic != QZ_MAGIC) return QZ_ERR_INVALID_ARG;
    qz_ctx_t *cctx = qz_get_ctx_by_id(rt, ctx_id);
    if (!cctx || !cctx->jsctx) return QZ_ERR_NOT_FOUND;
    if (ctx_id == rt->active_ctx_id) return QZ_ERR_BUSY;
    /* G3: let extensions save state before suspend (all no-ops today, reserved for
     * extension state persistence) */
    if (qz_ext_suspend_all(rt, cctx) < 0) return QZ_ERR_GENERIC;
    JSContext *ctx = cctx->jsctx;
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue fn = JS_GetPropertyStr(ctx, g, "__qz_ctx_capture__");
    JS_FreeValue(ctx, g);
    if (!JS_IsFunction(ctx, fn)) {
        JS_FreeValue(ctx, fn);
        return QZ_ERR_NOT_SUPPORTED;
    }
    JSValue bytes = JS_Call(ctx, fn, JS_UNDEFINED, 0, NULL);
    JS_FreeValue(ctx, fn);
    if (JS_IsException(bytes)) {
        JS_FreeValue(ctx, bytes);
        return QZ_ERR_GENERIC;
    }
    size_t len = 0;
    const uint8_t *data = JS_GetUint8Array(ctx, &len, bytes);
    if (!data) data = JS_GetArrayBuffer(ctx, &len, bytes);
    int rc = (data && qz_write_file(state_path, (const char *)data, len) == 0)
             ? QZ_OK : QZ_ERR_IO;
    JS_FreeValue(ctx, bytes);
    /* G1: destroy the ctx after a successful write to free memory. The slot is set
     * to NULL by qz_ctx_destroy and later rebuilt there by qz_ctx_rebuild; on a write
     * failure the ctx is kept so the host can retry. */
    if (rc == QZ_OK) qz_ctx_destroy_host(rt, cctx);
    return rc;
}

int qz_ctx_rebuild(qz_t *rt, int ctx_id, const char *script_ref, const char *state_path)
{
    if (!rt || rt->magic != QZ_MAGIC) return QZ_ERR_INVALID_ARG;
    if (ctx_id < 0 || ctx_id >= QZ_MAX_CONTEXTS) return QZ_ERR_INVALID_ARG;
    if (ctx_id == rt->active_ctx_id) return QZ_ERR_BUSY;

    /* Destroy any leftover old instance in the target slot first */
    if (rt->contexts[ctx_id]) {
        qz_ctx_destroy_host(rt, rt->contexts[ctx_id]);
    }

    qz_ctx_t *cctx = qz_ctx_create_at(rt, ctx_id);
    if (!cctx) return QZ_ERR_NO_MEMORY;
    if (qz_ctx_wire_up(rt, cctx) != 0) return QZ_ERR_GENERIC;

    int rc = QZ_OK;
    /* Same as above: script_ref must be evaluated on the rebuilt child ctx */
    rt->active_ctx_id = ctx_id;
    if (script_ref && script_ref[0]) {
        char *err = NULL;
        if (qz_eval_internal(rt, script_ref, &err) != 0) {
            free(err);
            rc = QZ_ERR_GENERIC;
        }
    }
    if (rc == QZ_OK && state_path && state_path[0]) {
        char *buf = NULL;
        size_t blen = 0;
        if (qz_read_file(state_path, &buf, &blen) == 0) {
            rc = qz_ctx_restore_bytes(rt, cctx, buf, blen);
            free(buf);
        } else {
            rc = QZ_ERR_IO;
        }
    }
    /* G3: let extensions restore state after a successful restore (active is not yet
     * back on the main ctx, so hooks can safely eval on the child ctx). A failure
     * counts as an overall restore failure: fall through to the destroy path below. */
    if (rc == QZ_OK && qz_ext_resume_all(rt, cctx) < 0) rc = QZ_ERR_GENERIC;
    if (rt->contexts[0]) rt->active_ctx_id = 0;
    if (rc != QZ_OK) {
        qz_ctx_destroy_host(rt, cctx);
        return rc;
    }
    return ctx_id;
}

int qz_ctx_destroy_id(qz_t *rt, int ctx_id)
{
    if (!rt || rt->magic != QZ_MAGIC) return QZ_ERR_INVALID_ARG;
    if (ctx_id == rt->active_ctx_id) return QZ_ERR_BUSY;
    qz_ctx_t *cctx = qz_get_ctx_by_id(rt, ctx_id);
    if (!cctx) return QZ_ERR_NOT_FOUND;
    qz_ctx_destroy_host(rt, cctx);
    return QZ_OK;
}
