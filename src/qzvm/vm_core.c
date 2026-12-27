/*
 * qzvm VM 核心语义 —— eval / 字节码编译 / rt 查询。
 *
 * 边界治理（2026-10-09）：这 5 个函数原定义在宿主层（src/host/qzjs.c 的
 * qz_compile/qz_eval_internal/qz_eval_bytecode_internal，src/host/bridge.c 的
 * qz_get_rt_from_ctx/qz_get_rt_from_jsrt），但均为 VM 引擎语义（纯 quickjs
 * API + qz_t 结构查询，无宿主 I/O 依赖）。移入 qzvm，消除 VM → 宿主反向依赖：
 *   - 宿主层经 base/qz_rt.h 声明调用（qz_compile 由 cli.c/qzc.c 用，
 *     qz_get_rt_from_* 由宿主扩展 ext_* 用）
 *   - VM 内（context.c/ext_wamr.c/qzc.c）直接同层调用
 */

#include "base/qz_rt.h"
#include <string.h>
#include <stdlib.h>

/* ===== 从 src/host/qzjs.c / src/host/bridge.c 移入（边界治理：eval/rt 查询是 VM 语义）===== */
int qz_eval_internal(qz_t *rt, const char *script, char **err)
{
    JSContext *ctx = qz_get_active_jsctx(rt);
    if (!ctx) return -1;

    JSValue val = JS_Eval(ctx, script, strlen(script), "<initial>",
                          JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(val)) {
        if (err) {
            JSValue exc = JS_GetException(ctx);
            const char *msg = JS_ToCString(ctx, exc);
            *err = msg ? strdup(msg) : NULL;
            if (msg) JS_FreeCString(ctx, msg);
            JS_FreeValue(ctx, exc);
        }
        JS_FreeValue(ctx, val);
        return -1;
    }
    JS_FreeValue(ctx, val);
    return 0;
}

/* 在活动 context 上执行预编译字节码（JS_ReadObject + JS_EvalFunction）。
 * 用于编译期注入的 JS（worker 启动垫片等），与 qz_eval_internal 的
 * 错误提取语义一致。 */
int qz_eval_bytecode_internal(qz_t *rt, const uint8_t *code, size_t len,
                                char **err)
{
    JSContext *ctx = qz_get_active_jsctx(rt);
    if (!ctx) return -1;

    JSValue obj = JS_ReadObject(ctx, code, len, JS_READ_OBJ_BYTECODE);
    if (JS_IsException(obj)) {
        if (err) {
            JSValue exc = JS_GetException(ctx);
            const char *msg = JS_ToCString(ctx, exc);
            *err = msg ? strdup(msg) : NULL;
            if (msg) JS_FreeCString(ctx, msg);
            JS_FreeValue(ctx, exc);
        }
        JS_FreeValue(ctx, obj);
        return -1;
    }
    JSValue val = JS_EvalFunction(ctx, obj);
    if (JS_IsException(val)) {
        if (err) {
            JSValue exc = JS_GetException(ctx);
            const char *msg = JS_ToCString(ctx, exc);
            *err = msg ? strdup(msg) : NULL;
            if (msg) JS_FreeCString(ctx, msg);
            JS_FreeValue(ctx, exc);
        }
        JS_FreeValue(ctx, val);
        return -1;
    }
    JS_FreeValue(ctx, val);
    return 0;
}

#ifndef QZ_VM_GUEST
/* Internal pal object for the context owning `ctx` (borrowed value). */
JSValue qz_ctx_get_pal_obj(JSContext *ctx)
{
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) return JS_UNDEFINED;
    for (int i = 0; i < QZ_MAX_CONTEXTS; i++) {
        qz_ctx_t *c = rt->contexts[i];
        if (c && c->jsctx == ctx) return c->pal_obj;
    }
    return JS_UNDEFINED;
}

/* Internal namespace object held on the pal object (never globalThis). */
JSValue qz_ctx_get_internal_obj(JSContext *ctx)
{
    JSValue pal = qz_ctx_get_pal_obj(ctx);
    if (!JS_IsObject(pal)) return JS_UNDEFINED;
    return JS_GetPropertyStr(ctx, pal, "__qz_internal");
}

JSValue qz_ctx_get_internal_fn(JSContext *ctx, const char *name)
{
    JSValue intr = qz_ctx_get_internal_obj(ctx);
    if (!JS_IsObject(intr)) { JS_FreeValue(ctx, intr); return JS_UNDEFINED; }
    JSValue fn = JS_GetPropertyStr(ctx, intr, name);
    JS_FreeValue(ctx, intr);
    return fn;
}
#endif

#ifdef QZ_USE_MOCK_LIBUV
#ifndef QZ_VM_GUEST
static JSValue qz_test_internal_get(JSContext *ctx, JSValueConst this_val,
                                    int argc, JSValueConst *argv, int magic,
                                    JSValueConst *func_data)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv); QZ_UNUSED(magic);
    const char *name = JS_ToCString(ctx, func_data[1]);
    if (!name) return JS_EXCEPTION;
    JSValue v = JS_GetPropertyStr(ctx, func_data[0], name);
    JS_FreeCString(ctx, name);
    return v;
}

static JSValue qz_test_internal_set(JSContext *ctx, JSValueConst this_val,
                                    int argc, JSValueConst *argv, int magic,
                                    JSValueConst *func_data)
{
    QZ_UNUSED(this_val); QZ_UNUSED(magic);
    if (argc < 1) return JS_UNDEFINED;
    const char *name = JS_ToCString(ctx, func_data[1]);
    if (!name) return JS_EXCEPTION;
    JS_SetPropertyStr(ctx, func_data[0], name, JS_DupValue(ctx, argv[0]));
    JS_FreeCString(ctx, name);
    return JS_UNDEFINED;
}

/* Test-only: mirror internal namespace members onto globalThis as accessors so
 * legacy white-box tests that call/patch __qz_* keep working. Production never
 * installs these globals. */
void qz_test_expose_internal(JSContext *ctx)
{
    static const char *names[] = {
        "__qz_dispatch__", "__qz_serialize__", "__qz_deserialize__",
        "__qz_port_moved__", "__qz_port_xfer_frame__", "__qz_port_frame_body__",
        "__qz_lookup_port__", "__qz_port_frame_op__", "__qz_route_port_message__",
        "__qz_endpoint_dead__", "__qz_port_from_ref__", "__qz_storage_dispatch__",
        "__qz_worker_post__", "__qz_drain_workers__", "__qz_drain_timed_out__",
        "__qz_drained__", "__qz_ctx_capture__", "__qz_ctx_restore__",
        "__qz_sw_mode__", NULL
    };
    JSValue intr = qz_ctx_get_internal_obj(ctx);
    if (!JS_IsObject(intr)) { JS_FreeValue(ctx, intr); return; }
    JSValue g = JS_GetGlobalObject(ctx);
    for (int i = 0; names[i]; i++) {
        JSValue data[2] = { JS_DupValue(ctx, intr), JS_NewString(ctx, names[i]) };
        JSValue get = JS_NewCFunctionData(ctx, qz_test_internal_get, 0, 0, 2, data);
        JSValue set = JS_NewCFunctionData(ctx, qz_test_internal_set, 1, 0, 2, data);
        JS_FreeValue(ctx, data[0]);
        JS_FreeValue(ctx, data[1]);
        JSAtom atom = JS_NewAtom(ctx, names[i]);
        JS_DefinePropertyGetSet(ctx, g, atom, get, set,
                                JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
        JS_FreeAtom(ctx, atom);
    }
    JS_FreeValue(ctx, intr);
    JS_FreeValue(ctx, g);
}
#endif
#endif

#ifndef QZ_VM_GUEST
/* Evaluate the worker boot bytecode with the context's internal pal object
 * temporarily reachable as __native_inject__, then remove the global again.
 * Worker-boot is internal code; users never see __native__ / __native_inject__. */
int qz_eval_worker_boot(qz_t *rt, char **err)
{
    qz_ctx_t *cctx = rt && rt->contexts[rt->active_ctx_id >= 0 ? rt->active_ctx_id : 0]
                         ? rt->contexts[rt->active_ctx_id >= 0 ? rt->active_ctx_id : 0]
                         : NULL;
    if (!cctx || !cctx->jsctx) return -1;
    JSContext *ctx = cctx->jsctx;
    JSValue g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "__native_inject__",
                      JS_DupValue(ctx, cctx->pal_obj));
    JS_FreeValue(ctx, g);
    int rc = qz_eval_bytecode_internal(rt, qz_default_worker_boot,
                                       qz_default_worker_boot_len, err);
    g = JS_GetGlobalObject(ctx);
    JSAtom atom = JS_NewAtom(ctx, "__native_inject__");
    JS_DeleteProperty(ctx, g, atom, 0);
    JS_FreeAtom(ctx, atom);
    JS_FreeValue(ctx, g);
    return rc;
}
#endif

qz_t *qz_get_rt_from_ctx(JSContext *ctx)
{
    if (!ctx) {
        return NULL;
    }
    return qz_get_rt_from_jsrt(JS_GetRuntime(ctx));
}

qz_t *qz_get_rt_from_jsrt(JSRuntime *jsrt)
{
    qz_t *rt = (qz_t *)JS_GetRuntimeOpaque(jsrt);
    if (!rt || rt->magic != QZ_MAGIC) {
        return NULL;
    }
    return rt;
}

/* ================================================================
 * Helper: get qz_ctx_t from JSContext — iterate rt->contexts
 * to find the one matching jsctx
 * ================================================================ */

/* ===== 从 src/host/qzjs.c 移入（边界治理：编译是 VM 能力）===== */
int qz_compile(const char *source, size_t len, const char *filename,
               uint8_t **out, size_t *out_len, char **err)
{
    if (err) *err = NULL;
    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    if (!source || !out || !out_len) {
        if (err) *err = strdup("qz_compile: bad arguments");
        return -1;
    }

    /* 一次性 JSRuntime/JSContext：与运行实例同引擎构建（同一份链接的
     * quickjs-ng），字节码格式天然匹配；编译后即弃，不触碰任何 qz_t。 */
    JSRuntime *jsrt = JS_NewRuntime();
    if (!jsrt) {
        if (err) *err = strdup("qz_compile: out of memory");
        return -1;
    }
    JSContext *ctx = JS_NewContext(jsrt);
    if (!ctx) {
        JS_FreeRuntime(jsrt);
        if (err) *err = strdup("qz_compile: out of memory");
        return -1;
    }

    /* 与 qz_eval_internal 对齐：恒为全局脚本（qzjs 的初始程序不支持
     * ES module —— 含 import/export 的源请走源码路径自带报错）。 */
    JSValue obj = JS_Eval(ctx, source, len,
                          filename ? filename : "<compile>",
                          JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(obj)) {
        if (err) {
            JSValue exc = JS_GetException(ctx);
            const char *msg = JS_ToCString(ctx, exc);
            *err = msg ? strdup(msg) : NULL;
            if (msg) JS_FreeCString(ctx, msg);
            JS_FreeValue(ctx, exc);
        }
        JS_FreeContext(ctx);
        JS_FreeRuntime(jsrt);
        return -1;
    }

    size_t sz = 0;
    uint8_t *bc = JS_WriteObject(ctx, &sz, obj, JS_WRITE_OBJ_BYTECODE);
    JS_FreeValue(ctx, obj);
    if (!bc) {
        if (err) {
            JSValue exc = JS_GetException(ctx);
            const char *msg = JS_ToCString(ctx, exc);
            *err = msg ? strdup(msg) : NULL;
            if (msg) JS_FreeCString(ctx, msg);
            JS_FreeValue(ctx, exc);
        }
        JS_FreeContext(ctx);
        JS_FreeRuntime(jsrt);
        return -1;
    }

    /* JS_WriteObject 缓冲走 js_malloc（引擎分配器）；拷到宿主 malloc 块，
     * 让 qz_free（普通 free）安全释放，避免分配器语义耦合。 */
    uint8_t *copy = (uint8_t *)malloc(sz ? sz : 1);
    if (!copy) {
        js_free(ctx, bc);
        JS_FreeContext(ctx);
        JS_FreeRuntime(jsrt);
        if (err) *err = strdup("qz_compile: out of memory");
        return -1;
    }
    memcpy(copy, bc, sz);
    js_free(ctx, bc);
    JS_FreeContext(ctx);
    JS_FreeRuntime(jsrt);

    *out = copy;
    *out_len = sz;
    return 0;
}

/* ================================================================
 * qzjs 线程侧内部函数（thread.c 调用）
 * ================================================================ */



/* ================================================================
 * tick 原语（原 host/thread.c 的 qz_flush_microtasks 上移，M3）
 *
 * 在安全点排空 JS 微任务 / 待执行 job，返回本轮处理数。纯 quickjs API，
 * 零 libuv —— 宿主每轮 uv_run 后调它拉模块推进（§5.4 tick 拉模型）。
 * ================================================================ */
int qz_tick(qz_t *rt)
{
    int total = 0, n;
    JSContext *job_ctx = NULL;
    while ((n = JS_ExecutePendingJob(rt->jsrt, &job_ctx)) > 0) total += n;
    return total;
}