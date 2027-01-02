#include <math.h>
#include <time.h>
/*
 * qzvm guest entry — in-module wasm32 reactor（IN_MODULE_DESIGN.md §6/§7 M4→M5）。
 *
 * QZ_VM_GUEST 专用：guest 编成 wasm32-wasi reactor，无 main/无 loop，宿主加载
 * 模块后经导出驱动（§5.4 tick 拉模型）。本 TU 把导出落到内核三源
 * （context.c / vm_core.c / ext_lifecycle.c）上，并经 qz_host.* import 调宿主
 * 能力（§10.3/§10.4）。
 *
 * 导出面（§6）：qz_create / qz_eval* / qz_tick / qz_destroy + 结果读出
 * （qz_result_ptr/len，供 M5 smoke 校验）。
 *   - C 符号用 qz_guest_* 前缀（避免与宿主侧 qz_create/qz_destroy 同名）；
 *     wasm 导出名经 __attribute__((export_name)) 映射到设计名。
 *   - 句柄 = guest 线性内存里的 qz_t*（i32），宿主当不透明句柄传回，不 deref。
 *
 * M5 异步回流（§10.4）：guest 持 resolve(JSValue)，qz_host_fs_read 发起 → host
 * 完成入队 → qz_tick → qz_host_drain 拉 {op_id,status,len,data} → 按 op_id 找
 * resolve → JS_Call。**去自旋**：tick 每轮 drain 一批后 return，宿主下轮再调。
 * 事件大于 drain 缓冲（512B）时按续块分片（len<0 = 本续块长度），guest 按
 * op_id 重组完再 resolve/reject。
 *
 * M5 限制（M6 消除）：单 rt（op 表为 static）；单次 drain ≤ 512B（大事件分片）；无 pal 全量
 * 移植（只 fsRead 一个原语作 proof）；reject 仅传错误串。完整 import 面 + js_pal_*
 * 移 guest 属 M6（§10.5）。
 */
#ifndef QZ_VM_GUEST
#error "guest_entry.c 仅用于 QZ_VM_GUEST 构建（qzvm-guest target）"
#endif

#include "base/qz_rt.h"
#include "qzjs/ext_textcodec.h"
#include <stdlib.h>
#include <string.h>

/* tagged undefined：与 emitter 的 i64ConstBits(0, 0x7ff90000) 一致。 */
#define QZ_UNDEF_HANDLE ((int64_t)((uint64_t)0x7FF9ULL << 48))

static int64_t qz_new_arr_from_js(JSContext *ctx, JSValue arr);

/* ── 宿主能力 import（§10.3/§10.4）────────────────────────────────── */
/* §10.4 import 拉：拉 host 侧完成队列，返回写入 [buf] 的字节数（0=无）。
 * 事件格式：[op_id:i32][status:i32][len:i32][data...status==0 为文件内容，
 * status!=0 为错误串；len<0 表示还有续块，值为本块长度]。
 * qz_tick 每轮 drain 一批 → dispatch → return（去自旋）。 */

/* M5 proof 原语（定义在文末；qz_guest_create 先引用）。 */
static JSValue js_guest_fs_read(JSContext *ctx, JSValueConst this_val,
                                int argc, JSValueConst *argv);
static JSValue js_set_result(JSContext *ctx, JSValueConst this_val,
                             int argc, JSValueConst *argv);
#ifdef QZ_QZJS_GUEST
static JSValue js_guest_log_value(JSContext *ctx, JSValueConst this_val,
                                  int argc, JSValueConst *argv);
static JSValue js_qzc_read_file_sync(JSContext *ctx, JSValueConst this_val,
                                     int argc, JSValueConst *argv);
static JSValue js_qzc_post_message(JSContext *ctx, JSValueConst this_val,
                                   int argc, JSValueConst *argv);
#endif
__attribute__((import_module("qz_host"), import_name("drain")))
extern int qz_host_drain(void *buf, int max);

/* §10.3 fs：发起异步读，返回 op_id（>0）；host 完成后经 drain 回流。 */
__attribute__((import_module("qz_host"),
                import_name("fs_read")))
extern int qz_host_fs_read(const char *path, int len);
#ifdef QZ_QZJS_GUEST
__attribute__((import_module("qz_host"), import_name("fs_read_sync")))
extern int32_t qz_host_fs_read_sync(const char *path, int32_t len,
                                    uint8_t *out, int32_t cap);
__attribute__((import_module("qz_host"), import_name("post_message")))
extern int32_t qz_host_post_message(const char *data, int32_t len);
/* SQLite 由宿主 qzjs 提供（原生扩展），guest 不编 sqlite：open 返回句柄，
 * call 把结果 JSON 写进 out（返回长度；缓冲区不足返回负的所需长度），close 释放。 */
__attribute__((import_module("qz_host"), import_name("sqlite_open")))
extern int32_t qz_host_sqlite_open(const char *path, int32_t len);
__attribute__((import_module("qz_host"), import_name("sqlite_call")))
extern int32_t qz_host_sqlite_call(int32_t db, int32_t op, const char *sql, int32_t sql_len,
                                   const char *params, int32_t params_len,
                                   char *out, int32_t cap);
__attribute__((import_module("qz_host"), import_name("sqlite_close")))
extern void qz_host_sqlite_close(int32_t db);
#endif

/* M6b: TLS current_rt — qz_guest_eval 进入设, qz_guest_add（被 emitter 产物经
 * multi-module 调, 无 rt handle 参数）读。wasm 单线程, static 等价 TLS。
 * 完整 in-module 流程: host 调 qz_create→qz_eval→JS 调 emitter→emitter 调
 * qz.add→qz_guest_add 读 g_current_rt→qz_get_active_jsctx→ctx→JS_Add。 */
static qz_t *g_current_rt = NULL;
static JSAtom g_pojo_keys_atom = JS_ATOM_NULL;
static JSContext *g_pojo_keys_ctx = NULL;
/* M6b: 宿主写入的字符串表基址（0=未设置，此时 i32 id 按偏移直读）。
 * 由宿主经导出 __set_strtab(base:i32) 设定，见 qzvm.js。*/
static uint32_t g_strtab_base = 0;
uint32_t qz_strtab_base_addr(void) { return g_strtab_base; }

/* ── M5 op 表（单 rt；M6 per-rt 化 + 移入 qz_t guest 块）───────────── */
#define QZ_GUEST_MAX_OPS 64
struct qz_guest_op {
    int       in_use;
    int32_t   op_id;
    JSValue   resolve;
    JSValue   reject;
    /* 大于 drain 缓冲的事件分片送回：累积数据与已收长度。 */
    char     *acc;
    int       acc_len;
    int       acc_cap;
};
static struct qz_guest_op g_ops[QZ_GUEST_MAX_OPS];
static int32_t g_next_op_id = 1;

/* M5 结果读出槽：JS 侧 __qz_set_result 把 resolve 的值写进来，宿主经
 * qz_result_ptr/len 从 guest 内存读。M6 改为宿主直接 eval 取 global。 */
static char *g_result = NULL;
static int   g_result_len = 0;
/* C 侧原语抛出的可捕获异常值（JS 语义错误：reduce 空数组、冻结对象写入等）。
 * in-module 档 C 侧 JS_Throw* 的 pending exception 到不了产物的 __err(global1)，
 * 故 C 原语改把错误对象存此槽，由 emitter 的 _emitErrCheck 调 qz.take_err 取回
 * 写入 __err → catch 绑定拿到该 TypeError/RangeError 句柄。 */
static JSValue g_throw_val;
static int g_throw_set = 0;
/* 产物全局 __err 无法被 C 直接读：产物 trampoline（闭包/类方法/ctor）退出时
 * 若 __err≠0，先调 qz.wasm_threw(__err) 报到此处并清零 __err。C 在直接 wasm
 * 路径经 qz.take_err 取回；在 JS 包装回调里转成 QuickJS 异常。 */
static int64_t g_wasm_threw_val = 0;
static int g_wasm_threw_set = 0;
static int qz_js_throw_pending_wasm(JSContext *ctx);

#define QZ_GUEST_DRAIN_BUF 512

/* 事件分片重组：宿主 drain 缓冲只有 QZ_GUEST_DRAIN_BUF 字节，大于它的事件
 * 按 dlen<0（续块，长度为 -dlen）分多次送回；按 op_id 累积到 op 槽。
 * 返回 0 成功，-1 内存不足。 */
static int guest_op_append(struct qz_guest_op *op, const char *data, int len)
{
    if (op->acc_len + len > op->acc_cap) {
        int cap = op->acc_cap ? op->acc_cap : 256;
        while (cap < op->acc_len + len) cap *= 2;
        char *p = (char *)realloc(op->acc, (size_t)cap);
        if (!p) return -1;
        op->acc = p;
        op->acc_cap = cap;
    }
    memcpy(op->acc + op->acc_len, data, (size_t)len);
    op->acc_len += len;
    return 0;
}

/* 结束一个 op 槽：用累积数据 resolve（ok）或 reject，然后释放回调与缓冲。 */
static void guest_op_finish(JSContext *jctx, struct qz_guest_op *op, int ok,
                            const char *data, int len)
{
    JSValue val = JS_NewStringLen(jctx, data, (size_t)len);
    JSValue fn = ok ? op->resolve : op->reject;
    JSValue other = ok ? op->reject : op->resolve;
    JSValue ret = JS_Call(jctx, fn, JS_UNDEFINED, 1, &val);
    JS_FreeValue(jctx, ret);
    JS_FreeValue(jctx, val);
    JS_FreeValue(jctx, fn);
    JS_FreeValue(jctx, other);
    free(op->acc);
    op->acc = NULL;
    op->acc_len = 0;
    op->acc_cap = 0;
    op->resolve = JS_UNDEFINED;
    op->reject = JS_UNDEFINED;
    op->in_use = 0;
}

/* ── 内核导出包装 ────────────────────────────────────────────────── */

static qz_t *rt_from(uint32_t h) { return (qz_t *)(uintptr_t)h; }

/* 事件桥：从线性内存 [ptr,len) 取事件串（宿主每请求写入）。 */
static JSValue js_guest_event_arg(JSContext *ctx, JSValueConst this_val,
                                  int argc, JSValueConst *argv)
{
    (void)this_val;
    int64_t raw_ptr = 0, raw_len = 0;
    if (argc < 2 || JS_ToInt64Ext(ctx, &raw_ptr, argv[0]) != 0
        || JS_ToInt64Ext(ctx, &raw_len, argv[1]) != 0) return JS_EXCEPTION;   // 接受 BigInt（wasm i64 实参）
    if (raw_ptr < 0 || raw_len < 0) return JS_ThrowRangeError(ctx, "__qzEventArg: bad range");
    return JS_NewStringLen(ctx, (const char *)(uintptr_t)raw_ptr, (size_t)raw_len);
}

#ifdef QZ_QZJS_GUEST
/* ── sqlite 桥（内部约定，无 ABI 承诺）─────────────────────────────────
 * 宿主 qzjs 有原生 sqlite 扩展，guest 不编 sqlite。数据面统一 JSON：
 * 参数与结果都是 JSON 串，避免自定义二进制协议；错误也用 JSON 信封带回，
 * 由 guest 侧 shim 抛成 SqliteError。 */
static JSValue js_guest_sqlite_open(JSContext *ctx, JSValueConst this_val,
                                    int argc, JSValueConst *argv)
{
    (void)this_val;
    const char *path = ":memory:";
    int owned = argc > 0 && !JS_IsUndefined(argv[0]);
    if (owned) {
        path = JS_ToCString(ctx, argv[0]);
        if (!path) return JS_EXCEPTION;
    }
    int32_t h = qz_host_sqlite_open(path, (int32_t)strlen(path));
    if (owned) JS_FreeCString(ctx, path);
    if (h < 0) return JS_ThrowTypeError(ctx, "sqlite open failed");
    return JS_NewInt32(ctx, h);
}

static JSValue js_guest_sqlite_call(JSContext *ctx, JSValueConst this_val,
                                    int argc, JSValueConst *argv)
{
    (void)this_val;
    int32_t db = 0, op = 0;
    if (argc < 4 || JS_ToInt32(ctx, &db, argv[0]) != 0 || JS_ToInt32(ctx, &op, argv[1]) != 0)
        return JS_EXCEPTION;
    size_t sql_len = 0, params_len = 0;
    const char *sql = JS_ToCStringLen(ctx, &sql_len, argv[2]);
    if (!sql) return JS_EXCEPTION;
    const char *params = "";
    if (!JS_IsUndefined(argv[3])) {
        params = JS_ToCStringLen(ctx, &params_len, argv[3]);
        if (!params) { JS_FreeCString(ctx, sql); return JS_EXCEPTION; }
    }
    JSValue out = JS_EXCEPTION;
    int32_t cap = 65536;
    for (int tries = 0; tries < 4; tries++) {
        char *buf = (char *)malloc((size_t)cap);
        if (!buf) break;
        int32_t n = qz_host_sqlite_call(db, op, sql, (int32_t)sql_len,
                                        params, (int32_t)params_len, buf, cap);
        if (n >= 0) { out = JS_NewStringLen(ctx, buf, (size_t)n); free(buf); break; }
        free(buf);
        cap = -n;   /* 宿主返回所需长度：扩容重试 */
    }
    if (!JS_IsUndefined(argv[3])) JS_FreeCString(ctx, params);
    JS_FreeCString(ctx, sql);
    if (JS_IsException(out)) return JS_ThrowRangeError(ctx, "sqlite: result too large");
    return out;
}

static JSValue js_guest_sqlite_close(JSContext *ctx, JSValueConst this_val,
                                     int argc, JSValueConst *argv)
{
    (void)this_val;
    int32_t db = 0;
    if (argc < 1 || JS_ToInt32(ctx, &db, argv[0]) != 0) return JS_EXCEPTION;
    qz_host_sqlite_close(db);
    return JS_UNDEFINED;
}

/* sqlite 全局 shim：native 扩展的 API 形状（open → exec/run/get/all/close）。 */
static const char qz_sqlite_shim[] =
    "(function () {\n"
    "    var g = globalThis;\n"
    "    if (g.sqlite) return;\n"
    "    function mkerr(msg) { var e = new Error(msg); e.name = \"SqliteError\"; return e; }\n"
    "    function call(h, op, sql, params) {\n"
    "        var r = JSON.parse(__qzSqliteCall(h, op, String(sql), JSON.stringify(params === undefined ? [] : params)));\n"
    "        if (!r.ok) throw mkerr(r.error);\n"
    "        return r.value;\n"
    "    }\n"
    "    function makeDb(h) {\n"
    "        return {\n"
    "            exec: function (sql) { call(h, 0, sql, []); },\n"
    "            run: function (sql, params) { return call(h, 1, sql, params); },\n"
    "            get: function (sql, params) { var v = call(h, 2, sql, params); return v === null ? undefined : v; },\n"
    "            all: function (sql, params) { return call(h, 3, sql, params); },\n"
    "            close: function () { __qzSqliteClose(h); }\n"
    "        };\n"
    "    }\n"
    "    g.sqlite = {\n"
    "        open: function (p) {\n"
    "            var h = __qzSqliteOpen(p === undefined ? \":memory:\" : String(p));\n"
    "            if (h < 0) throw mkerr(\"sqlite open failed\");\n"
    "            return makeDb(h);\n"
    "        }\n"
    "    };\n"
    "})()\n";
#endif /* QZ_QZJS_GUEST */

void qz_guest_destroy(uint32_t h);   /* 定义在下方，shim 失败时清理 */

/* performance.now()：单调毫秒。产物里的 performance 是宿主提供的对象，
 * 与 Node 的 globalThis.performance 同形（undici/pi 用它计时）。 */
static int64_t qz_ret(JSContext *ctx, JSValue r);
static JSValue qz_tojs(JSContext *ctx, int64_t b);
static void qz_pojo_cache_clear(JSContext *ctx);
static void qz_pmeta_clear(void);
static void qz_symprop_clear(JSContext *ctx);
static void qz_note_key(JSContext *ctx, JSValue obj, const char *name, size_t len);
static void qz_set_throw(JSContext *ctx, JSValue err);
static JSValue js_guest_timer_arm(JSContext *ctx, JSValueConst this_val, int argc,
                                 JSValueConst *argv, int magic);
static JSValue js_guest_timer_clear(JSContext *ctx, JSValueConst this_val, int argc,
                                   JSValueConst *argv, int magic);
static JSValue js_guest_perf_now(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return JS_NewFloat64(ctx, (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6);
}

 
/* qz_create：建 JSRuntime + 主 realm（内核 qz_ctx_create）+ 注册 M5 原语
 * （fsRead / __qz_set_result）为 global。完整 polyfill/pal 属 M6。 */
__attribute__((export_name("qz_create")))
uint32_t qz_guest_create(uint32_t cfg_ptr, uint32_t cfg_len)
{
    (void)cfg_ptr; (void)cfg_len;
    qz_t *rt = (qz_t *)calloc(1, sizeof(qz_t));
    if (!rt) return 0;
    rt->magic = QZ_MAGIC;
    rt->active_ctx_id = -1;
    rt->jsrt = JS_NewRuntime();
    if (!rt->jsrt) { free(rt); return 0; }
    /* Half the 2 MiB wasm shadow stack: deep JS/C recursion reports a
     * catchable RangeError before the host wasm stack or .bss is exhausted. */
    JS_SetMaxStackSize(rt->jsrt, 512 * 1024);
    /* qz_get_rt_from_ctx() reads JS_GetRuntimeOpaque(); without this the guest
     * has no way back to qz_t and qz_text_encoding_init() silently returns
     * (host qz_create sets it in src/host/qzjs.c). */
    JS_SetRuntimeOpaque(rt->jsrt, rt);
    qz_ctx_t *ctx = qz_ctx_create(rt, NULL);
    if (!ctx) { JS_FreeRuntime(rt->jsrt); free(rt); return 0; }
    rt->active_ctx_id = ctx->context_id;

    /* 注册 M5 proof 原语：fsRead（异步，§10.4 回流）+ __qz_set_result（结果
     * 读出）。完整 pal 面（43 个 js_pal_*）移 guest 属 M6。 */
    JSContext *jctx = ctx->jsctx;
    JSValue g = JS_GetGlobalObject(jctx);
    JS_SetPropertyStr(jctx, g, "fsRead",
        JS_NewCFunction(jctx, js_guest_fs_read, "fsRead", 1));
    JS_SetPropertyStr(jctx, g, "__qz_set_result",
        JS_NewCFunction(jctx, js_set_result, "__qz_set_result", 1));
    JSValue perf = JS_NewObject(jctx);
    JS_SetPropertyStr(jctx, perf, "now", JS_NewCFunction(jctx, js_guest_perf_now, "now", 0));
    JS_SetPropertyStr(jctx, g, "performance", perf);
    qz_text_encoding_init(jctx);
    JS_SetPropertyStr(jctx, g, "setTimeout",
        JS_NewCFunctionMagic(jctx, js_guest_timer_arm, "setTimeout", 2, JS_CFUNC_generic_magic, 0));
    JS_SetPropertyStr(jctx, g, "setInterval",
        JS_NewCFunctionMagic(jctx, js_guest_timer_arm, "setInterval", 2, JS_CFUNC_generic_magic, 1));
    JS_SetPropertyStr(jctx, g, "clearTimeout",
        JS_NewCFunctionMagic(jctx, js_guest_timer_clear, "clearTimeout", 1, JS_CFUNC_generic_magic, 0));
    JS_SetPropertyStr(jctx, g, "clearInterval",
        JS_NewCFunctionMagic(jctx, js_guest_timer_clear, "clearInterval", 1, JS_CFUNC_generic_magic, 1));
    /* 事件桥（内部约定，无 ABI 承诺）：宿主把事件串写进线性内存，按 (ptr,len) 取。 */
    JS_SetPropertyStr(jctx, g, "__qzEventArg",
        JS_NewCFunction(jctx, js_guest_event_arg, "__qzEventArg", 2));
#ifdef QZ_QZJS_GUEST
    JS_SetPropertyStr(jctx, g, "__qzSqliteOpen",
        JS_NewCFunction(jctx, js_guest_sqlite_open, "__qzSqliteOpen", 1));
    JS_SetPropertyStr(jctx, g, "__qzSqliteCall",
        JS_NewCFunction(jctx, js_guest_sqlite_call, "__qzSqliteCall", 4));
    JS_SetPropertyStr(jctx, g, "__qzSqliteClose",
        JS_NewCFunction(jctx, js_guest_sqlite_close, "__qzSqliteClose", 1));
    JSValue console_obj = JS_NewObject(jctx);
    const char *console_methods[] = {"log", "info", "warn", "error"};
    for (size_t i = 0; i < sizeof(console_methods) / sizeof(console_methods[0]); i++) {
        JSValue method = JS_NewCFunction(jctx, js_guest_log_value, console_methods[i], 1);
        JS_SetPropertyStr(jctx, console_obj, console_methods[i], method);
    }
    JS_SetPropertyStr(jctx, g, "console", console_obj);
    JS_SetPropertyStr(jctx, g, "__qzcReadFileSync",
        JS_NewCFunction(jctx, js_qzc_read_file_sync, "__qzcReadFileSync", 1));
    JS_SetPropertyStr(jctx, g, "__qzcPostMessage",
        JS_NewCFunction(jctx, js_qzc_post_message, "__qzcPostMessage", 1));
    /* shim 失败 = sqlite 面不可用：不静默留空，整个 guest 创建失败（loader 报 qz_create failed）。 */
    JSValue shim = JS_Eval(jctx, qz_sqlite_shim, sizeof(qz_sqlite_shim) - 1,
                           "<sqlite-shim>", JS_EVAL_TYPE_GLOBAL);
    int shim_ok = !JS_IsException(shim);
    JS_FreeValue(jctx, shim);
    if (!shim_ok) { JS_FreeValue(jctx, g); qz_guest_destroy((uint32_t)(uintptr_t)rt); return 0; }
#endif
    JS_FreeValue(jctx, g);
    g_current_rt = rt;  /* M6b: 宿主驱动原语（emitter 产物经 multi-module 调 qz.*）需活动 rt */

    return (uint32_t)(uintptr_t)rt;
}

__attribute__((export_name("qz_destroy")))
void qz_guest_destroy(uint32_t h)
{
    qz_t *rt = rt_from(h);
    if (!rt || rt->magic != QZ_MAGIC) return;
    { JSContext *jctx = qz_get_active_jsctx(rt); if (jctx) qz_symprop_clear(jctx); }
    qz_pmeta_clear();
    /* 先清 op 表（释放持留的 resolve/reject），再拆 realm。 */
    for (int i = 0; i < QZ_GUEST_MAX_OPS; i++) {
        if (g_ops[i].in_use) {
            JSContext *jctx = qz_get_active_jsctx(rt);
            if (jctx) {
                JS_FreeValue(jctx, g_ops[i].resolve);
                JS_FreeValue(jctx, g_ops[i].reject);
            }
            free(g_ops[i].acc);
            g_ops[i].acc = NULL;
            g_ops[i].acc_len = 0;
            g_ops[i].acc_cap = 0;
            g_ops[i].in_use = 0;
        }
    }
    free(g_result); g_result = NULL; g_result_len = 0;
    { JSContext *jctx = qz_get_active_jsctx(rt); if (jctx) qz_pojo_cache_clear(jctx); }
    g_pojo_keys_atom = JS_ATOM_NULL;
    g_pojo_keys_ctx = NULL;
    for (int i = 0; i < QZ_MAX_CONTEXTS; i++) {
        if (rt->contexts[i]) qz_ctx_destroy(rt, rt->contexts[i]);
    }
    if (g_current_rt == rt) g_current_rt = NULL;
    if (rt->jsrt) JS_FreeRuntime(rt->jsrt);
    rt->magic = 0;
    free(rt);
    /* The host process may exit without a libc exit(), so flush whatever the
     * guest's stdio buffered (QuickJS console output is fully buffered on a pipe). */
    fflush(stdout);
    fflush(stderr);
}

/* qz_eval：在活动 realm 上 eval 全局脚本。源经 ptr+len 传，guest 内拷 NUL
 * 终止后调内核 qz_eval_internal。 */
__attribute__((export_name("qz_eval")))
int qz_guest_eval(uint32_t h, const char *src, int len)
{
    qz_t *rt = rt_from(h);
    if (!rt || rt->magic != QZ_MAGIC) return -1;
    if (!src || len < 0) return -1;
    char *buf = (char *)malloc((size_t)len + 1);
    if (!buf) return -1;
    memcpy(buf, src, (size_t)len);
    buf[len] = '\0';
    char *err = NULL;
    qz_t *prev = g_current_rt;
    g_current_rt = rt;  /* M6b: 供 qz_guest_add（emitter 产物经 multi-module 调）读 */
    int rc = qz_eval_internal(rt, buf, &err);
    g_current_rt = prev;  /* 恢复（qz_create 已设为 rt，宿主驱动原语仍可调；避免悬空） */
    free(buf);
    free(err);
    return rc;
}

/* qz_eval_bytecode: execute QuickJS bytecode produced by qz_compile at qzc
 * build time. The qzc loader uses this for interpJs instead of evaluating
 * generated JS source at run time. */
__attribute__((export_name("qz_eval_bytecode")))
int qz_guest_eval_bytecode(uint32_t h, const uint8_t *code, int len)
{
    qz_t *rt = rt_from(h);
    if (!rt || rt->magic != QZ_MAGIC) return -1;
    if (!code || len <= 0) return -1;
    char *err = NULL;
    qz_t *prev = g_current_rt;
    g_current_rt = rt;
    int rc = qz_eval_bytecode_internal(rt, code, (size_t)len, &err);
    g_current_rt = prev;
    free(err);
    return rc;
}

/* ── 定时器表：setTimeout / setInterval 的宿主队列，qz_tick 驱动 ─────────
 * wasm 侧只持 timer id（number）；回调是闭包或宿主函数句柄，到点经
 * closure_call 分派。CLOCK_MONOTONIC 由 wasi-libc 的 clock_time_get 提供。 */
#define QZ_TIMER_CAP 64
static struct { int in_use; int id; double due_ms, interval_ms; int64_t cb; } g_timers[QZ_TIMER_CAP];
static int g_timer_next_id = 1;
static double qz_mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}
static int qz_timers_pending(void)
{
    for (int i = 0; i < QZ_TIMER_CAP; i++) if (g_timers[i].in_use) return 1;
    return 0;
}
/* 前向：闭包分派（定义于 closure_call 节）。*/
int64_t qz_guest_closure_call(int64_t handle, int64_t a0, int64_t a1, int64_t a2,
                              int64_t a3, int64_t ovf, int64_t recv);
static int qz_timers_fire(void)
{
    int fired = 0;
    double now = qz_mono_ms();
    for (int i = 0; i < QZ_TIMER_CAP; i++) {
        if (!g_timers[i].in_use || g_timers[i].due_ms > now) continue;
        int64_t cb = g_timers[i].cb;
        if (g_timers[i].interval_ms > 0) g_timers[i].due_ms = now + g_timers[i].interval_ms;
        else g_timers[i].in_use = 0;
        qz_guest_closure_call(cb, QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE,
                              QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE);
        fired++;
    }
    return fired;
}
static int64_t qz_timer_arm_handle(int64_t cb, double delay, int repeat)
{
    if (!(delay >= 0)) delay = 0;                 /* NaN / 负数 → 0 */
    if (delay > 2147483647.0) delay = 2147483647.0;
    for (int i = 0; i < QZ_TIMER_CAP; i++) {
        if (g_timers[i].in_use) continue;
        g_timers[i].in_use = 1;
        g_timers[i].id = g_timer_next_id++;
        g_timers[i].due_ms = qz_mono_ms() + delay;
        g_timers[i].interval_ms = repeat ? (delay > 0 ? delay : 1) : 0;
        g_timers[i].cb = cb;
        double d = (double)g_timers[i].id;
        int64_t out;
        memcpy(&out, &d, sizeof out);
        return out;
    }
    return QZ_UNDEF_HANDLE;
}
static void qz_timer_clear_handle(int64_t id_bits)
{
    double d;
    memcpy(&d, &id_bits, sizeof d);
    int id = (int)d;
    for (int i = 0; i < QZ_TIMER_CAP; i++)
        if (g_timers[i].in_use && g_timers[i].id == id) { g_timers[i].in_use = 0; break; }
}
__attribute__((export_name("timer_set")))
int64_t qz_guest_timer_set(int64_t cb, int64_t delay_bits, int32_t repeat)
{
    double delay;
    memcpy(&delay, &delay_bits, sizeof delay);
    return qz_timer_arm_handle(cb, delay, repeat);
}
__attribute__((export_name("timer_clear")))
int64_t qz_guest_timer_clear(int64_t id_bits)
{
    qz_timer_clear_handle(id_bits);
    return QZ_UNDEF_HANDLE;
}
/* JS-global timer functions for interp (async/generator) code: the emitter's
 * timer lowering only covers wasm-emitted calls, but native JS in the interp
 * realm calls setTimeout/clearTimeout by name. */
static JSValue js_guest_timer_arm(JSContext *ctx, JSValueConst this_val, int argc,
                                 JSValueConst *argv, int magic)
{
    (void)this_val;
    if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "timer callback must be a function");
    double delay = 0;
    if (argc > 1 && JS_ToFloat64(ctx, &delay, argv[1])) return JS_EXCEPTION;
    int64_t cb = qz_ret(ctx, JS_DupValue(ctx, argv[0]));
    return qz_tojs(ctx, qz_timer_arm_handle(cb, delay, magic ? 1 : 0));
}
static JSValue js_guest_timer_clear(JSContext *ctx, JSValueConst this_val, int argc,
                                   JSValueConst *argv, int magic)
{
    (void)this_val; (void)magic;
    if (argc < 1) return JS_UNDEFINED;
    double d = 0;
    if (JS_ToFloat64(ctx, &d, argv[0])) return JS_EXCEPTION;
    int64_t bits;
    memcpy(&bits, &d, sizeof bits);
    qz_timer_clear_handle(bits);
    return JS_UNDEFINED;
}

/* qz_tick：§5.4/§10.4 tick 拉模型——先拉 host 完成队列并 dispatch resolve，
 * 再排空 JS 微任务（resolve 的 JS_Call 把 .then reaction 入 job 队列，由后续
 * qz_tick 跑）。**去自旋**：drain 一批后 return，宿主下轮再调。 */
__attribute__((export_name("qz_tick")))
int qz_guest_tick(uint32_t h)
{
    qz_t *rt = rt_from(h);
    if (!rt || rt->magic != QZ_MAGIC) return -1;
    qz_t *prev_rt = g_current_rt;
    g_current_rt = rt;
    JSContext *jctx = qz_get_active_jsctx(rt);
    int dispatched = 0;
    if (jctx) {
        for (;;) {
            char buf[QZ_GUEST_DRAIN_BUF];
            int n = qz_host_drain(buf, (int)sizeof(buf));
            if (n < 12) break;  /* 0 = 无事件；< 12 = 不完整，丢弃 */
            int32_t op_id, status, dlen;
            memcpy(&op_id,  buf,     4);
            memcpy(&status, buf + 4, 4);
            memcpy(&dlen,   buf + 8, 4);
            int avail = n - 12;
            /* dlen<0 = 续块（长度 -dlen），>=0 = 末块。 */
            int more = dlen < 0;
            int chunk = more ? -dlen : dlen;
            /* 按 op_id 找 op 表槽 */
            int slot = -1;
            for (int i = 0; i < QZ_GUEST_MAX_OPS; i++) {
                if (g_ops[i].in_use && g_ops[i].op_id == op_id) { slot = i; break; }
            }
            if (slot < 0) continue;  /* 未知 op_id（已销毁？），丢 */
            struct qz_guest_op *op = &g_ops[slot];
            if (chunk > avail || guest_op_append(op, buf + 12, chunk) != 0) {
                /* 协议错误/内存不足：拒绝，绝不把截断数据当成功 resolve。 */
                const char *msg = chunk > avail ? "fsRead: host event truncated"
                                               : "fsRead: out of memory";
                guest_op_finish(jctx, op, 0, msg, (int)strlen(msg));
                dispatched++;
                continue;
            }
            if (more) continue;  /* 还有续块，等下一次 drain */
            guest_op_finish(jctx, op, status == 0, op->acc ? op->acc : "", op->acc_len);
            dispatched++;
        }
    }
    /* 触发到期定时器，再排空微任务（resolve/reject 与 timer 回调的 .then 在此跑） */
    int timers = qz_timers_fire();
    int micro = qz_tick(rt);
    g_current_rt = prev_rt;
    /* 未到期但仍有定时器：返回非零让宿主循环继续等（Node 在定时器耗尽前不退出）。 */
    return dispatched + micro + timers + ((timers == 0 && qz_timers_pending()) ? 1 : 0);
}

/* ── M5 proof 原语：fsRead（异步，§10.4 回流）────────────────────── */
/* fsRead(path) -> Promise<string>。建 Promise，调 qz_host_fs_read 拿 op_id，
 * resolve/reject 存 op 表，等 qz_tick 的 drain dispatch 回流。 */
static JSValue js_guest_fs_read(JSContext *ctx, JSValueConst this_val,
                                int argc, JSValueConst *argv)
{
    (void)this_val;
    if (argc < 1) return JS_ThrowTypeError(ctx, "fsRead requires path argument");
    size_t plen = 0;
    const char *path = JS_ToCStringLen(ctx, &plen, argv[0]);
    if (!path) return JS_EXCEPTION;

    JSValue resolving[2];
    JSValue promise = JS_NewPromiseCapability(ctx, resolving);
    if (JS_IsException(promise)) { JS_FreeCString(ctx, path); return JS_EXCEPTION; }

    int32_t op_id = qz_host_fs_read(path, (int)plen);
    JS_FreeCString(ctx, path);
    if (op_id <= 0) {
        JS_FreeValue(ctx, resolving[0]);
        JS_FreeValue(ctx, resolving[1]);
        return JS_ThrowTypeError(ctx, "fsRead: host launch failed");
    }
    int slot = -1;
    for (int i = 0; i < QZ_GUEST_MAX_OPS; i++) {
        if (!g_ops[i].in_use) { slot = i; break; }
    }
    if (slot < 0) {
        JS_FreeValue(ctx, resolving[0]);
        JS_FreeValue(ctx, resolving[1]);
        return JS_ThrowOutOfMemory(ctx);
    }
    g_ops[slot].in_use  = 1;
    g_ops[slot].op_id   = op_id;
    /* NewPromiseCapability 给的 resolving_funcs 是 borrowed ref（caller 须
     * FreeValue 或 Dup 持有）；表要跨 tick 持有，DupValue。 */
    g_ops[slot].resolve = JS_DupValue(ctx, resolving[0]);
    g_ops[slot].reject  = JS_DupValue(ctx, resolving[1]);
    JS_FreeValue(ctx, resolving[0]);
    JS_FreeValue(ctx, resolving[1]);
    return promise;
}

#ifdef QZ_QZJS_GUEST
static JSValue js_qzc_read_file_sync(JSContext *ctx, JSValueConst this_val,
                                     int argc, JSValueConst *argv)
{
    (void)this_val;
    if (argc < 1) return JS_ThrowTypeError(ctx, "__qzcReadFileSync requires path");
    size_t path_len = 0;
    const char *path = JS_ToCStringLen(ctx, &path_len, argv[0]);
    if (!path) return JS_EXCEPTION;
    int32_t size = qz_host_fs_read_sync(path, (int32_t)path_len, NULL, 0);
    if (size < 0) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "__qzcReadFileSync: host read failed");
    }
    uint8_t *data = (uint8_t *)malloc((size_t)size + 1);
    if (!data) { JS_FreeCString(ctx, path); return JS_ThrowOutOfMemory(ctx); }
    int32_t got = qz_host_fs_read_sync(path, (int32_t)path_len, data, size);
    JS_FreeCString(ctx, path);
    if (got < 0 || (uint32_t)got > (uint32_t)size) {
        free(data);
        return JS_ThrowTypeError(ctx, "__qzcReadFileSync: file changed while reading");
    }
    JSValue value = JS_NewStringLen(ctx, (const char *)data, (size_t)got);
    free(data);
    return value;
}

static JSValue js_qzc_post_message(JSContext *ctx, JSValueConst this_val,
                                   int argc, JSValueConst *argv)
{
    (void)this_val;
    if (argc < 1) return JS_ThrowTypeError(ctx, "__qzcPostMessage requires JSON text");
    size_t len = 0;
    const char *json = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!json) return JS_EXCEPTION;
    int32_t rc = qz_host_post_message(json, (int32_t)len);
    JS_FreeCString(ctx, json);
    if (rc != 0) return JS_ThrowTypeError(ctx, "__qzcPostMessage: host post failed");
    return JS_UNDEFINED;
}
#endif

/* __qz_set_result(v)：M5 结果读出——JS 把 resolve 值写进静态槽，宿主经
 * qz_result_ptr/len 从 guest 内存读。M6 改宿主直接 eval 取 global。 */
static JSValue js_set_result(JSContext *ctx, JSValueConst this_val,
                             int argc, JSValueConst *argv)
{
    (void)this_val;
    if (argc < 1) return JS_UNDEFINED;
    size_t l = 0;
    const char *s = JS_ToCStringLen(ctx, &l, argv[0]);
    if (!s) return JS_UNDEFINED;
    char *nb = (char *)malloc(l ? l : 1);
    if (nb) { memcpy(nb, s, l); free(g_result); g_result = nb; g_result_len = (int)l; }
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

/* ── 结果读出导出（M5 smoke 用；M6 移除，宿主直接 eval）──────────── */
__attribute__((export_name("qz_result_ptr")))
uint32_t qz_guest_result_ptr(void)
{
    return (uint32_t)(uintptr_t)g_result;
}

__attribute__((export_name("qz_result_len")))
int qz_guest_result_len(void)
{
    return g_result_len;
}

/* ── M6b PoC: qz_add 包装 QuickJS（multi-module import 链接验证）────────── */
/* emitter 产物 import "qz" "qz_add" (i64,i64)->i64 链接到此。
 * 阶段2 包装 QuickJS：g_current_rt 有效（qz_guest_eval 设）时，解 i64 NaN-box
 * → f64 → JS_NewFloat64 → JS_Add（JS 加法语义，含 string concat 等）→ JS_ToFloat64
 * → 装回 i64。g_current_rt NULL（test_add.wasm 直接调, 未经 qz_eval 流）时
 * fallback a+b（验 multi-module 链接机制, 不验 QuickJS 语义）。
 * 前提: emitter 产物 import "qz" "memory" 共享 libqzvm linear memory。
 * NaN-box 句柄（0x7FF9/0x7FFA/0x7FFB）后续: 当前只处理数值(f64 位型),
 * 句柄解 tag + handle table 是 M6b 完整落地工程。 */
static int64_t qz_ret(JSContext *ctx, JSValue r);
static JSValue qz_tojs(JSContext *ctx, int64_t b);
static const char *qz_str_by_id(int32_t id, size_t *out_len);
static int32_t qz_str_id_of(const char *s, size_t len);
int64_t qz_guest_prop_get(int64_t recv, int32_t keyId);
static const char *qz_clsmeta_err_builtin(int32_t clsId);
static int32_t qz_field_index_named(const char *want, size_t wlen);
static int64_t qz_inst_this_handle(JSContext *ctx, JSValueConst this_val);
static void qz_fnval_clear(JSContext *ctx);

/* OrdinaryToPrimitive(default): attempt valueOf then toString for objects. */
static JSValue qz_to_primitive_default(JSContext *ctx, JSValue v)
{
    if (!JS_IsObject(v)) return JS_DupValue(ctx, v);
    /* Symbol.toPrimitive 优先；方法返回对象或非函数值 → TypeError。 */
    JSValue glob = JS_GetGlobalObject(ctx);
    JSValue symCtor = JS_GetPropertyStr(ctx, glob, "Symbol");
    JS_FreeValue(ctx, glob);
    JSValue toPrim = JS_GetPropertyStr(ctx, symCtor, "toPrimitive");
    JS_FreeValue(ctx, symCtor);
    if (JS_IsSymbol(toPrim)) {
        JSAtom atom = JS_ValueToAtom(ctx, toPrim);
        JS_FreeValue(ctx, toPrim);
        JSValue fn = atom != JS_ATOM_NULL ? JS_GetProperty(ctx, v, atom) : JS_EXCEPTION;
        if (atom != JS_ATOM_NULL) JS_FreeAtom(ctx, atom);
        if (JS_IsException(fn)) return fn;
        if (!JS_IsUndefined(fn) && !JS_IsNull(fn)) {
            if (!JS_IsFunction(ctx, fn)) {
                JS_FreeValue(ctx, fn);
                return JS_ThrowTypeError(ctx, "Symbol.toPrimitive is not a function");
            }
            JSValue hint = JS_NewString(ctx, "default");
            JSValue r = JS_Call(ctx, fn, v, 1, &hint);
            JS_FreeValue(ctx, hint); JS_FreeValue(ctx, fn);
            if (JS_IsException(r)) return r;
            if (!JS_IsObject(r)) return r;
            JS_FreeValue(ctx, r);
            return JS_ThrowTypeError(ctx, "Cannot convert object to primitive value");
        }
        JS_FreeValue(ctx, fn);
    } else {
        JS_FreeValue(ctx, toPrim);
    }
    static const char *order[2] = { "valueOf", "toString" };
    for (int i = 0; i < 2; i++) {
        JSValue fn = JS_GetPropertyStr(ctx, v, order[i]);
        if (JS_IsException(fn)) return fn;
        if (JS_IsFunction(ctx, fn)) {
            JSValue r = JS_Call(ctx, fn, v, 0, NULL);
            JS_FreeValue(ctx, fn);
            if (JS_IsException(r)) return r;
            if (!JS_IsObject(r)) return r;
            JS_FreeValue(ctx, r);
        } else {
            JS_FreeValue(ctx, fn);
        }
    }
    return JS_ThrowTypeError(ctx, "Cannot convert object to primitive value");
}

static int64_t qz_propagate_throw(JSContext *ctx)
{
    JSValue ex = JS_GetException(ctx);
    if (JS_IsException(ex)) JS_FreeValue(ctx, ex);
    else qz_set_throw(ctx, ex);
    return (int64_t)((uint64_t)0x7FF9 << 48);
}

__attribute__((export_name("add")))
int64_t qz_guest_add(int64_t a, int64_t b)
{
    if (!g_current_rt) return a + b;  /* fallback: 未经 qz_eval 流 */
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return a + b;
    /* 数值快路径：两位型都不是句柄 → f64 加法（无跨界，最优）。 */
    uint64_t ua = (uint64_t)a, ub = (uint64_t)b;
    uint16_t ta = (uint16_t)(ua >> 48), tb = (uint16_t)(ub >> 48);
    int aH = (ta >= 0x7FF8 && ta <= 0x7FFF) && !(ta == 0x7FF8 && (uint32_t)ua == 0);
    int bH = (tb >= 0x7FF8 && tb <= 0x7FFF) && !(tb == 0x7FF8 && (uint32_t)ub == 0);
    if (!aH && !bH) {
        double fa, fb;
        memcpy(&fa, &a, sizeof(double));
        memcpy(&fb, &b, sizeof(double));
        double fr = fa + fb;
        int64_t r;
        memcpy(&r, &fr, sizeof(double));
        return r;
    }
    /* 含句柄（字符串/对象/BigInt…）：ToPrimitive(default) 后，任一为字符串则
     * ToString 拼接，否则按数值加法（1 + true === 2，对象走 valueOf/toString）。 */
    JSValue va = qz_tojs(ctx, a), vb = qz_tojs(ctx, b);
    JSValue pa = qz_to_primitive_default(ctx, va);
    JSValue pb = JS_IsException(pa) ? JS_UNDEFINED : qz_to_primitive_default(ctx, vb);
    int64_t out = 0;
    if (JS_IsException(pa) || JS_IsException(pb)) {
        if (!JS_IsException(pa)) JS_FreeValue(ctx, pa);
        if (!JS_IsException(pb)) JS_FreeValue(ctx, pb);
        out = qz_propagate_throw(ctx);
    } else if (JS_IsString(pa) || JS_IsString(pb)) {
        JSValue sa = JS_ToString(ctx, pa);
        JSValue sb = JS_IsException(sa) ? JS_UNDEFINED : JS_ToString(ctx, pb);
        if (JS_IsException(sa) || JS_IsException(sb)) {
            out = qz_propagate_throw(ctx);
        } else {
            size_t la = 0, lb = 0;
            const char *sa_s = JS_ToCStringLen(ctx, &la, sa);
            const char *sb_s = JS_ToCStringLen(ctx, &lb, sb);
            if (sa_s && sb_s) {
                char *buf = (char *)malloc(la + lb + 1);
                if (buf) {
                    memcpy(buf, sa_s, la); memcpy(buf + la, sb_s, lb); buf[la + lb] = 0;
                    JSValue vr = JS_NewStringLen(ctx, buf, la + lb);
                    out = qz_ret(ctx, vr);
                    JS_FreeValue(ctx, vr);
                    free(buf);
                }
            } else out = qz_propagate_throw(ctx);
            if (sa_s) JS_FreeCString(ctx, sa_s);
            if (sb_s) JS_FreeCString(ctx, sb_s);
        }
        if (!JS_IsException(sa)) JS_FreeValue(ctx, sa);
        if (!JS_IsException(sb)) JS_FreeValue(ctx, sb);
    } else {
        double fa = 0, fb = 0;
        int rca = JS_ToFloat64(ctx, &fa, pa);
        int rcb = rca >= 0 ? JS_ToFloat64(ctx, &fb, pb) : -1;
        if (rca < 0 || rcb < 0) {
            out = qz_propagate_throw(ctx);
        } else {
            JSValue vr = JS_NewFloat64(ctx, fa + fb);
            out = qz_ret(ctx, vr);
            JS_FreeValue(ctx, vr);
        }
    }
    if (!JS_IsException(pa)) JS_FreeValue(ctx, pa);
    if (!JS_IsException(pb)) JS_FreeValue(ctx, pb);
    JS_FreeValue(ctx, va); JS_FreeValue(ctx, vb);
    return out;
}

/* ── M6b: handle table（0x7FF9 句柄，复杂原语基础）────────── */
/* qz_tojs(0x7FF9|idx) → g_handles[idx]（JS_DupValue）。
 * qz_ret(对象/闭包等非数值/字符串/布尔) → 注册 handle → 0x7FF9|idx。
 * PoC 简化: static array + 不释放（泄漏接受）；refcount + 生命周期管理完整落地工程。 */
#define QZ_MAX_HANDLES 65536
static JSValue g_handles[QZ_MAX_HANDLES];
static int g_handle_count = 3;   /* 槽 0=undefined / 1=null / 2=HOLE（emitter 固定约定），真实句柄从 3 起 */

/* ── M6b: toJS/ret C 最小版（112 原语基础——统一 NaN-box 编解码）────────── */
/* toJS(b): i64 NaN-box → JSValue。数值(f64 位型) → JS_NewFloat64;
 *   字符串句柄(0x7FFA|off) → JS_NewStringLen(从共享 memory 读)。
 * ret(r): JSValue → i64 NaN-box。数值 → f64 位型;
 *   字符串 → malloc buffer [len][utf8] → 0x7FFA|off。
 * 其他 tag（0x7FF9 句柄/0x7FFB 数组/0x7FFC 布尔等）+ handle table 后续。
 * 参考 qzvm.js toJS/ret（~300 行 JS）C 移植，M6b 完整落地工程。 */
/* ── 闭包物化：把 wasm 侧闭包值（0x7FFF|off，内存 [slot:i32][env:i32]）
 * 包装成真正的 JS 函数对象。必要性：`f.prototype.m = …`、`typeof f`、
 * `f.name`、把闭包传给内建都要求它是 JS 对象；原实现让 qz_tojs 对 0x7FFF
 * 返回 undefined → 属性读写出错值（`ctor.prototype.m = f` 直接 TypeError）。
 * 缓存按 off 索引：同一闭包句柄必须映射到同一个 JS 函数（=== 语义）。*/
#define QZ_CLO_CACHE_MAX 4096
static JSValue g_clo_cache[QZ_CLO_CACHE_MAX];
static uint32_t g_clo_off[QZ_CLO_CACHE_MAX];
static int g_clo_count = 0;

static int64_t qz_lam_dispatch(int32_t slot, int32_t env, int64_t a0, int64_t a1,
                               int64_t a2, int64_t a3, int64_t ovf);

/* ── lambda 合成 this 表：宿主注入「该蹦床表槽是否收 this」。─────────────
 * emitter 的 lamMeta 逐 lambda 带 synthThis；C 侧按表槽索引查。
 * 无注入时一律视为非 synthThis（保守：不前置 receiver）。*/
static uint32_t g_lamsynth_base = 0;
static int32_t g_lamsynth_count = 0;

__attribute__((export_name("__set_lamsynth")))
void qz_guest_set_lamsynth(int32_t base, int32_t count)
{
    /* 新模块加载：bump arena 偏移与蹦床槽会复用，旧模块物化的闭包函数（name/length/体）必须失效。 */
    if (g_current_rt) {
        JSContext *ctx0 = qz_get_active_jsctx(g_current_rt);
        if (ctx0) {
            for (uint32_t i = 0; i < (uint32_t)g_clo_count; i++) JS_FreeValue(ctx0, g_clo_cache[i]);
            qz_fnval_clear(ctx0);
        }
    }
    g_clo_count = 0;
    g_lamsynth_base = (uint32_t)base;
    g_lamsynth_count = count;
}

static const unsigned char *qz_lam_row(int32_t slot)
{
    if (!g_lamsynth_base || slot < 0) return NULL;
    /* 表布局：[slotBase:i32][count:i32] 后跟 count 个 36 字节行：
     * (slot, synth, n, rest, fnLen, nameOff, nameLen, srcOff, srcLen)，均为 i32。*/
    const unsigned char *b = (const unsigned char *)(uintptr_t)g_lamsynth_base;
    int32_t n;
    memcpy(&n, b + 4, 4);
    for (int32_t i = 0; i < n; i++) {
        const unsigned char *row = b + 8 + i * 36;
        int32_t sl;
        memcpy(&sl, row, 4);
        if (sl == slot) return row;
    }
    return NULL;
}

static int qz_lam_synth_this(int32_t slot)
{
    const unsigned char *row = qz_lam_row(slot);
    int32_t sy = 0;
    if (row) memcpy(&sy, row + 4, 4);
    return sy;
}

static void qz_lam_info(int32_t slot, int32_t *pn, int32_t *prest)
{
    *pn = 0; *prest = 0;
    const unsigned char *row = qz_lam_row(slot);
    if (row) {
        memcpy(pn, row + 8, 4);
        memcpy(prest, row + 12, 4);
    }
}

static void qz_lam_fn_meta(int32_t slot, int32_t *plen, const char **pname, int32_t *pnamelen)
{
    *plen = 0; *pname = NULL; *pnamelen = 0;
    const unsigned char *row = qz_lam_row(slot);
    if (!row) return;
    int32_t nameOff = 0, nameLen = 0;
    memcpy(plen, row + 16, 4);
    memcpy(&nameOff, row + 20, 4);
    memcpy(&nameLen, row + 24, 4);
    if (nameOff > 0 && nameLen > 0) {
        *pname = (const char *)(uintptr_t)(uint32_t)nameOff;
        *pnamelen = nameLen;
    }
}
static void qz_lam_src(int32_t slot, const char **psrc, int32_t *psrclen)
{
    *psrc = NULL; *psrclen = 0;
    const unsigned char *row = qz_lam_row(slot);
    if (!row) return;
    int32_t srcOff = 0, srcLen = 0;
    memcpy(&srcOff, row + 28, 4);
    memcpy(&srcLen, row + 32, 4);
    if (srcOff > 0 && srcLen > 0) {
        *psrc = (const char *)(uintptr_t)(uint32_t)srcOff;
        *psrclen = srcLen;
    }
}
static JSValue qz_lam_src_tostring_cb(JSContext *ctx, JSValueConst this_val,
                                      int argc, JSValueConst *argv, int magic,
                                      JSValueConst *func_data)
{
    (void)this_val; (void)argc; (void)argv; (void)magic;
    int32_t slot = 0;
    JS_ToInt32(ctx, &slot, func_data[0]);
    const char *src = NULL; int32_t srcLen = 0;
    qz_lam_src(slot, &src, &srcLen);
    return src && srcLen > 0 ? JS_NewStringLen(ctx, src, (size_t)srcLen)
                             : JS_NewStringLen(ctx, "", 0);
}
static int64_t qz_host_obj_handle(JSContext *ctx, JSValue r);

/* CFunctionData 回调：func_data[0] = off(i32)，magic = 0。
 * JS 调用 → 读闭包值 [slot][env] → 走 wasm 分派 → 结果 tagged。*/
static JSValue qz_js_closure_cb(JSContext *ctx, JSValueConst this_val, int argc,
                                JSValueConst *argv, int magic, JSValueConst *func_data)
{
    (void)magic;
    int32_t off = 0;
    JS_ToInt32(ctx, &off, func_data[0]);
    int32_t slot = 0, env = 0;
    memcpy(&slot, (const void *)(uintptr_t)(uint32_t)off, 4);
    memcpy(&env, (const void *)(uintptr_t)((uint32_t)off + 4), 4);
    int64_t undef = (int64_t)((uint64_t)0x7FF9 << 48);
    /* synthThis 约定：带 `this` 形参的闭包，receiver 占第一个实参槽。
     * 物化后的函数被 `new f()` / `obj.m()` 调用时，this 必须透传给闭包体，
     * 否则 `this.v = 5` 写到一个空 receiver 上（读回 undefined）。*/
    /* synthThis 约定：只有带 `this` 形参的闭包（对象字面量方法 / 类方法体）
     * 在蹦床第一个实参槽收 receiver。普通闭包（map 回调等）没有该槽——
     * 无条件前置 this 会让实参整体错位（"null function or signature mismatch"）。
     * 判据来自宿主注入的 lamMeta（见 __set_lamsynth）。*/
    int synth = qz_lam_synth_this(slot);
    int64_t a[4];
    int nargs = synth ? 3 : 4;
    a[3] = undef;                                     /* 未传的第 4 实参槽必须初始化 */
    for (int i = 0; i < 3; i++) a[i] = i < argc ? qz_ret(ctx, argv[i]) : undef;
    if (synth) {
        a[3] = a[2]; a[2] = a[1]; a[1] = a[0];
        a[0] = (JS_IsUndefined(this_val) || JS_IsNull(this_val))
            ? undef : qz_host_obj_handle(ctx, JS_DupValue(ctx, this_val));
        int32_t pn = 0, prest = 0;
        qz_lam_info(slot, &pn, &prest);
        if (prest && pn > 1) {
            int32_t nFixUser = pn - 2;   /* pn 含 self；最后一个用户形参是 rest */
            if (nFixUser < 0) nFixUser = 0;
            JSValue arr = JS_NewArray(ctx);
            for (int i = nFixUser; i < argc; i++)
                JS_SetPropertyUint32(ctx, arr, (uint32_t)(i - nFixUser), JS_DupValue(ctx, argv[i]));
            int64_t restH = qz_new_arr_from_js(ctx, arr);
            JS_FreeValue(ctx, arr);
            a[1] = undef; a[2] = undef; a[3] = undef;
            for (int i = 1; i < pn - 1 && i <= 3; i++) {
                int ju = i - 1;
                a[i] = (ju < nFixUser && ju < argc) ? qz_ret(ctx, argv[ju]) : undef;
            }
            if (pn - 1 <= 3) a[pn - 1] = restH;
            int64_t r = qz_lam_dispatch(slot, env, a[0], a[1], a[2], a[3], undef);
            if (qz_js_throw_pending_wasm(ctx)) return JS_EXCEPTION;
            return qz_tojs(ctx, r);
        }
        int64_t ovf = undef;
        if (argc > 3) {   /* synthThis 的 ovf[0] = JS 实参 3（第 4 个用户实参） */
            JSValue arr = JS_NewArray(ctx);
            for (int i = 3; i < argc; i++)
                JS_SetPropertyUint32(ctx, arr, (uint32_t)(i - 3), JS_DupValue(ctx, argv[i]));
            ovf = qz_new_arr_from_js(ctx, arr);
            JS_FreeValue(ctx, arr);
        }
        int64_t r = qz_lam_dispatch(slot, env, a[0], a[1], a[2], a[3], ovf);
        if (qz_js_throw_pending_wasm(ctx)) return JS_EXCEPTION;
        return qz_tojs(ctx, r);
    }
    int64_t r = qz_lam_dispatch(slot, env, a[0], a[1], a[2], a[3], undef);
    (void)nargs;
    if (qz_js_throw_pending_wasm(ctx)) return JS_EXCEPTION;
    return qz_tojs(ctx, r);
}

/* 物化闭包为 JS 函数（惰性 + 缓存）。off 是闭包值低 32 位。*/
static JSValue qz_closure_materialize(JSContext *ctx, uint32_t off)
{
    for (int i = 0; i < g_clo_count; i++)
        if (g_clo_off[i] == off) return JS_DupValue(ctx, g_clo_cache[i]);
    JSValue data[1] = { JS_NewInt32(ctx, (int32_t)off) };
    JSValue fn = JS_NewCFunctionData(ctx, qz_js_closure_cb, 0, 0, 1, data);
    /* CFunctionData 产出的函数没有 .prototype，但 JS 函数都有（`new f()` 取它
     * 当实例原型；`f.prototype.m = …` 要能落上去）。补一个普通对象原型。*/
    if (JS_IsFunction(ctx, fn) && !JS_IsException(fn)) {
        int32_t slot = 0, fnLen = 0, nameLen = 0;
        const char *name = NULL;
        memcpy(&slot, (const void *)(uintptr_t)off, 4);
        qz_lam_fn_meta(slot, &fnLen, &name, &nameLen);
        if (fnLen > 0 && JS_DefinePropertyValueStr(ctx, fn, "length", JS_NewInt32(ctx, fnLen), JS_PROP_CONFIGURABLE) < 0)
            JS_FreeValue(ctx, JS_GetException(ctx));
        if (name && nameLen > 0 && JS_DefinePropertyValueStr(ctx, fn, "name", JS_NewStringLen(ctx, name, (size_t)nameLen), JS_PROP_CONFIGURABLE) < 0)
            JS_FreeValue(ctx, JS_GetException(ctx));
        const char *src = NULL; int32_t srcLen = 0;
        qz_lam_src(slot, &src, &srcLen);
        if (src && srcLen > 0) {
            JSValue dslot = JS_NewInt32(ctx, slot);
            JSValue tos = JS_NewCFunctionData(ctx, qz_lam_src_tostring_cb, 0, 0, 1, &dslot);
            if (JS_DefinePropertyValueStr(ctx, fn, "toString", tos, JS_PROP_CONFIGURABLE) < 0)
                JS_FreeValue(ctx, JS_GetException(ctx));
        }
        JSValue proto = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, fn, "prototype", proto);   /* 转移所有权 */
    }
    if (g_clo_count < QZ_CLO_CACHE_MAX) {
        g_clo_off[g_clo_count] = off;
        g_clo_cache[g_clo_count] = JS_DupValue(ctx, fn);
        g_clo_count++;
    }
    return fn;
}

/* ── in-module POJO/实例物化 ──────────────────────────────────────────
 * in-module 档对象字面量/实例是 wasm 线性内存块（不在句柄表里）。交给 C 侧
 * 内建（Object.keys/JSON.stringify/WeakMap…）必须物化成真 JS 对象。
 * 按偏移缓存同一 JS 对象以保持引用恒等（WeakMap 对象键、WeakRef.deref() === o）；
 * 命中时必须先按当前内存块清空旧自有属性再重灌——arena 块地址会被回收复用，
 * 只返回缓存会读到上一个对象的属性（静默错值）。冻结/密封块首次物化后把 JS
 * 对象冻结/密封并保留缓存（冻结带块内容签名，识别同位复用）；密封块每次刷新
 * 既有属性值。内建对物化对象的原地变异不回写内存（已知边界，见 IN_MODULE_DESIGN）。*/

/* in-module 档内存块偏移下界：libqzvm 段 [0, 12MiB)，产物 bump 从 12MiB 起
 * （emitter INMOD_HOST_LIMIT）。句柄表索引 < 65536，故 0x7FF9|低32 借此分离
 * 「表索引」与「内存偏移」。*/
#define QZ_POJO_MIN_OFF (12u << 20)

static int qz_is_pojo(int64_t b)
{
    if ((uint16_t)((uint64_t)b >> 48) != 0x7FF9) return 0;
    uint32_t off = (uint32_t)((uint64_t)b & 0xFFFFFFFFu);
    return off >= QZ_POJO_MIN_OFF;
}

static int32_t qz_field_index(int32_t nameStrId);
static uint32_t g_fields_base;   /* 定义见 __set_fields 节 */

/* 写保护标志存块内第 1 个字段槽（fieldMap 的 "__cls"，POJO 从不写它）：
 * 分配时被 _emitFillUndef 填成 undefined 句柄，故位标志不会与真实值冲突。
 * 存块内而非旁表——bump 复位会让偏移复用，旁表条目就成了错值。*/
#define QZ_POJO_FLAGS_FOFF 8u
#define QZ_POJO_FROZEN 1
#define QZ_POJO_SEALED 2
#define QZ_POJO_NONEXT 4

static int qz_pojo_flags(uint32_t off)
{
    int64_t raw = 0;
    memcpy(&raw, (const void *)(uintptr_t)(off + QZ_POJO_FLAGS_FOFF), 8);
    return (raw > 0 && raw <= 7) ? (int)raw : 0;
}

static void qz_pojo_set_flags(uint32_t off, int flags)
{
    int cur = qz_pojo_flags(off);
    int64_t raw = (int64_t)(cur | flags);
    memcpy((void *)(uintptr_t)(off + QZ_POJO_FLAGS_FOFF), &raw, 8);
}

#define QZ_POJO_CACHE_MAX 256
/* state: 0=可变, 1=已 JS 冻结, 2=已 JS 密封。frozen 缓存带块内容签名 sig，
 * 用于识别 arena 同位复用（复用后签名变 → 重建，避免返回旧冻结对象）。*/
static struct { uint32_t off; int32_t sz; int state; int is_inst; uint64_t sig; JSValue js; } g_pojo_cache[QZ_POJO_CACHE_MAX];
static int g_pojo_cache_n = 0;

static void qz_pojo_cache_clear(JSContext *ctx)
{
    if (ctx) {
        for (int i = 0; i < g_pojo_cache_n; i++)
            JS_FreeValue(ctx, g_pojo_cache[i].js);
    }
    g_pojo_cache_n = 0;
}

static void qz_pojo_cache_evict(JSContext *ctx, int i)
{
    JS_FreeValue(ctx, g_pojo_cache[i].js);
    g_pojo_cache_n--;
    if (i != g_pojo_cache_n) g_pojo_cache[i] = g_pojo_cache[g_pojo_cache_n];
    g_pojo_cache[g_pojo_cache_n].off = 0;
    g_pojo_cache[g_pojo_cache_n].sz = 0;
    g_pojo_cache[g_pojo_cache_n].state = 0;
    g_pojo_cache[g_pojo_cache_n].is_inst = 0;
    g_pojo_cache[g_pojo_cache_n].sig = 0;
    g_pojo_cache[g_pojo_cache_n].js = JS_UNDEFINED;
}

/* 块内容签名（跳过 __cls 写保护槽 off+8..15；含 size 与全部字段槽）。 */
static uint64_t qz_pojo_sig(uint32_t off, int32_t sz)
{
    uint64_t h = 1469598103934665603ULL;
    const unsigned char *p = (const unsigned char *)(uintptr_t)off;
    if (sz > 0 && sz < 16) sz = 0;
    for (int32_t i = 4; i < sz; i++) {
        if (i >= 8 && i < 16) continue;
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

/* ── 键序/显式属性名单：隐藏数组挂在私有 Symbol 键上（JS 反射不可见）── */
static JSAtom qz_pojo_keys_atom(JSContext *ctx)
{
    if (g_pojo_keys_atom != JS_ATOM_NULL && g_pojo_keys_ctx == ctx) return g_pojo_keys_atom;
    JSValue sym = JS_NewPrivateSymbol(ctx, "qz_keys");
    if (JS_IsException(sym)) { JS_FreeValue(ctx, JS_GetException(ctx)); return JS_ATOM_NULL; }
    JSAtom atom = JS_ValueToAtom(ctx, sym);
    JS_FreeValue(ctx, sym);
    g_pojo_keys_atom = atom;
    g_pojo_keys_ctx = ctx;
    return atom;
}

static JSValue qz_pojo_keys_get(JSContext *ctx, JSValue obj)
{
    JSAtom atom = qz_pojo_keys_atom(ctx);
    if (atom == JS_ATOM_NULL) return JS_UNDEFINED;
    if (!JS_IsObject(obj)) return JS_UNDEFINED;
    int has = JS_GetOwnProperty(ctx, NULL, obj, atom);
    if (has <= 0) {
        if (has < 0) JS_FreeValue(ctx, JS_GetException(ctx));
        return JS_UNDEFINED;
    }
    return JS_GetProperty(ctx, obj, atom);
}

static void qz_pojo_keys_define(JSContext *ctx, JSValue obj, JSValue arr)
{
    JSAtom atom = qz_pojo_keys_atom(ctx);
    if (atom == JS_ATOM_NULL) { JS_FreeValue(ctx, arr); return; }
    JS_DefinePropertyValue(ctx, obj, atom, arr, 0);
}

/* 名字是否在显式键名单里（区分「未赋值槽」与「显式 undefined」）。 */
static int qz_pojo_key_listed(JSContext *ctx, JSValue o, const char *name, size_t nlen)
{
    if (!JS_IsObject(o) || !name) return 0;
    JSValue arr = qz_pojo_keys_get(ctx, o);
    if (JS_IsException(arr)) { JS_FreeValue(ctx, JS_GetException(ctx)); return 0; }
    int found = 0;
    if (JS_IsArray(arr)) {
        JSValue lv = JS_GetPropertyStr(ctx, arr, "length");
        double f = 0; JS_ToFloat64(ctx, &f, lv);
        JS_FreeValue(ctx, lv);
        uint32_t n = (uint32_t)f;
        for (uint32_t i = 0; i < n && !found; i++) {
            JSValue e = JS_GetPropertyUint32(ctx, arr, i);
            size_t elen = 0;
            const char *es = JS_ToCStringLen(ctx, &elen, e);
            if (es && elen == nlen && memcmp(es, name, nlen) == 0) found = 1;
            JS_FreeCString(ctx, es);
            JS_FreeValue(ctx, e);
        }
    }
    JS_FreeValue(ctx, arr);
    return found;
}

static void qz_keys_del_name(JSContext *ctx, JSValue o, const char *ks, size_t klen)
{
    if (!JS_IsObject(o) || !ks) return;
    JSValue arr = qz_pojo_keys_get(ctx, o);
    if (JS_IsException(arr)) { JS_FreeValue(ctx, JS_GetException(ctx)); return; }
    if (JS_IsArray(arr)) {
        JSValue lv = JS_GetPropertyStr(ctx, arr, "length");
        double f = 0; JS_ToFloat64(ctx, &f, lv);
        JS_FreeValue(ctx, lv);
        uint32_t n = (uint32_t)f, w = 0;
        for (uint32_t i = 0; i < n; i++) {
            JSValue e = JS_GetPropertyUint32(ctx, arr, i);
            size_t elen = 0;
            const char *es = JS_ToCStringLen(ctx, &elen, e);
            int same = es && elen == klen && memcmp(es, ks, klen) == 0;
            JS_FreeCString(ctx, es);
            if (!same) { if (w != i) JS_SetPropertyUint32(ctx, arr, w, JS_DupValue(ctx, e)); w++; }
            JS_FreeValue(ctx, e);
        }
        JS_SetPropertyStr(ctx, arr, "length", JS_NewFloat64(ctx, (double)w));
    }
    JS_FreeValue(ctx, arr);
}

/* 属性元数据旁表：defineProperty 值描述符的 attrs 与非字段名 extra 值（按块偏移）。
 * bump 地址复用风险由 __set_fields 清缓存时同步清空处理（同 g_pojo_cache）。 */
typedef struct {
    uint32_t off;
    uint32_t nlen;
    char *name;
    int has_extra;
    int enumerable;
    int writable;
    int configurable;
    int is_acc;              /* 0=data 1=显式 accessor 2=隐式 Error stack accessor 3=stack 墓碑 */
    int64_t val;
    int64_t get_clo, set_clo;
    int stack_set;
    int64_t stack_val;
} qz_pmeta_t;
static qz_pmeta_t *g_pmeta = NULL;
static uint32_t g_pmeta_n = 0, g_pmeta_cap = 0;

static void qz_pmeta_clear(void)
{
    for (uint32_t i = 0; i < g_pmeta_n; i++) free(g_pmeta[i].name);
    g_pmeta_n = 0;
}

static qz_pmeta_t *qz_pmeta_find(uint32_t off, const char *name, size_t nlen)
{
    for (uint32_t i = 0; i < g_pmeta_n; i++)
        if (g_pmeta[i].off == off && g_pmeta[i].nlen == nlen && memcmp(g_pmeta[i].name, name, nlen) == 0)
            return &g_pmeta[i];
    return NULL;
}

static qz_pmeta_t *qz_pmeta_upsert(uint32_t off, const char *name, size_t nlen)
{
    qz_pmeta_t *m = qz_pmeta_find(off, name, nlen);
    if (m) return m;
    if (g_pmeta_n >= g_pmeta_cap) {
        uint32_t nc = g_pmeta_cap ? g_pmeta_cap * 2 : 32;
        qz_pmeta_t *np = (qz_pmeta_t *)realloc(g_pmeta, (size_t)nc * sizeof(qz_pmeta_t));
        if (!np) return NULL;
        g_pmeta = np; g_pmeta_cap = nc;
    }
    m = &g_pmeta[g_pmeta_n];
    m->name = (char *)malloc(nlen + 1);
    if (!m->name) return NULL;
    memcpy(m->name, name, nlen); m->name[nlen] = 0;
    m->off = off; m->nlen = (uint32_t)nlen;
    m->has_extra = 0; m->enumerable = 1; m->writable = 1; m->configurable = 1; m->is_acc = 0;
    m->val = (int64_t)0x7FF9000000000000ULL;
    m->get_clo = 0; m->set_clo = 0;
    m->stack_set = 0;
    m->stack_val = (int64_t)0x7FF9000000000000ULL;
    g_pmeta_n++;
    return m;
}

static void qz_pmeta_forget_extra(uint32_t off, const char *name, size_t nlen)
{
    for (uint32_t i = 0; i < g_pmeta_n; i++) {
        qz_pmeta_t *m = &g_pmeta[i];
        if (m->off == off && m->nlen == nlen && memcmp(m->name, name, nlen) == 0) {
            free(m->name);
            g_pmeta[i] = g_pmeta[g_pmeta_n - 1];
            g_pmeta_n--;
            return;
        }
    }
}

/* ── 符号键自有属性表（POJO/实例）─────────────────────────────────────
 * 键是 QuickJS JSValue symbol（dup 保留身份）；描述符/访问器与字符串 pmeta 同形。
 * 表随 __set_fields / destroy 清除；物化时按记录重建 JS 对象上的符号属性。*/
typedef struct {
    uint32_t off;
    JSValue key;
    int is_acc;
    int enumerable;
    int writable;
    int configurable;
    int64_t val;
    int64_t get_clo, set_clo;
} qz_symprop_t;
static qz_symprop_t *g_symprops = NULL;
static uint32_t g_symprop_n = 0, g_symprop_cap = 0;

static void qz_symprop_clear(JSContext *ctx)
{
    if (ctx) for (uint32_t i = 0; i < g_symprop_n; i++) JS_FreeValue(ctx, g_symprops[i].key);
    g_symprop_n = 0;
}

static qz_symprop_t *qz_symprop_find(uint32_t off, JSValue key)
{
    if (!JS_IsSymbol(key)) return NULL;
    const void *kp = JS_VALUE_GET_PTR(key);
    for (uint32_t i = 0; i < g_symprop_n; i++)
        if (g_symprops[i].off == off && JS_VALUE_GET_PTR(g_symprops[i].key) == kp) return &g_symprops[i];
    return NULL;
}

static qz_symprop_t *qz_symprop_upsert(JSContext *ctx, uint32_t off, JSValue key)
{
    qz_symprop_t *m = qz_symprop_find(off, key);
    if (m) return m;
    if (g_symprop_n >= g_symprop_cap) {
        uint32_t nc = g_symprop_cap ? g_symprop_cap * 2 : 16;
        qz_symprop_t *np = (qz_symprop_t *)realloc(g_symprops, (size_t)nc * sizeof(qz_symprop_t));
        if (!np) return NULL;
        g_symprops = np; g_symprop_cap = nc;
    }
    m = &g_symprops[g_symprop_n++];
    m->off = off;
    m->key = JS_DupValue(ctx, key);
    m->is_acc = 0;
    m->enumerable = 1; m->writable = 1; m->configurable = 1;
    m->val = (int64_t)0x7FF9000000000000ULL;
    m->get_clo = 0; m->set_clo = 0;
    return m;
}

static void qz_symprop_remove(JSContext *ctx, uint32_t off, JSValue key)
{
    qz_symprop_t *m = qz_symprop_find(off, key);
    if (!m) return;
    uint32_t i = (uint32_t)(m - g_symprops);
    JS_FreeValue(ctx, m->key);
    for (uint32_t j = i; j + 1 < g_symprop_n; j++) g_symprops[j] = g_symprops[j + 1];
    g_symprop_n--;
}

typedef struct {
    int exists;
    int is_acc;
    int writable;
    int enumerable;
    int configurable;
    int64_t val;
    int64_t get_clo, set_clo;
} qz_sym_state_t;

static void qz_symprop_state(uint32_t off, JSValue key, qz_sym_state_t *st)
{
    memset(st, 0, sizeof(*st));
    st->writable = st->enumerable = st->configurable = 1;
    st->val = (int64_t)0x7FF9000000000000ULL;
    qz_symprop_t *m = qz_symprop_find(off, key);
    if (!m) return;
    st->exists = 1;
    st->is_acc = m->is_acc;
    st->enumerable = m->enumerable;
    st->configurable = m->configurable;
    st->writable = m->is_acc ? 0 : m->writable;
    st->val = m->val;
    st->get_clo = m->get_clo; st->set_clo = m->set_clo;
    int flags = qz_pojo_flags(off);
    if (flags & (QZ_POJO_FROZEN | QZ_POJO_SEALED)) st->configurable = 0;
    if ((flags & QZ_POJO_FROZEN) && !st->is_acc) st->writable = 0;
}

/* ── Error 族实例自有 stack 访问器 ─────────────────────────────────────
 * 初始隐式存在（无 pmeta 或 is_acc=2）；读取首次按当前 name/message 合成并缓存；
 * 赋值只改访问器值；delete 置 is_acc=3 墓碑；墓碑后再赋值变可枚举数据属性。*/
static int qz_err_inst_off(uint32_t off)
{
    if (!off) return 0;
    int32_t cid = 0;
    memcpy(&cid, (const void *)(uintptr_t)off, 4);
    return qz_clsmeta_err_builtin(cid) != NULL;
}

static int64_t qz_err_field_raw(uint32_t off, const char *nm, size_t nlen)
{
    const int64_t UNDEF = (int64_t)0x7FF9000000000000ULL;
    qz_pmeta_t *m = qz_pmeta_find(off, nm, nlen);
    if (m && m->has_extra) return m->val;
    int32_t fi = qz_field_index_named(nm, nlen);
    if (fi >= 0) {
        int32_t sz = 0;
        memcpy(&sz, (const void *)(uintptr_t)(off + 4), 4);
        uint32_t foff = (uint32_t)(fi + 1) * 8u;
        if (foff + 8u <= (uint32_t)sz) {
            int64_t v = UNDEF;
            memcpy(&v, (const void *)(uintptr_t)(off + foff), 8);
            if ((uint64_t)v != (uint64_t)UNDEF) return v;
        }
    }
    return UNDEF;
}

static int qz_err_stack_active(uint32_t off)
{
    if (!qz_err_inst_off(off)) return 0;
    qz_pmeta_t *m = qz_pmeta_find(off, "stack", 5);
    return !m || m->is_acc == 2;
}

static int qz_err_stack_tomb(uint32_t off)
{
    if (!qz_err_inst_off(off)) return 0;
    qz_pmeta_t *m = qz_pmeta_find(off, "stack", 5);
    return m && m->is_acc == 3;
}

static JSValue qz_err_stack_compute(JSContext *ctx, uint32_t off)
{
    const int64_t UNDEF = (int64_t)0x7FF9000000000000ULL;
    JSValue nm = JS_UNDEFINED;
    int64_t nr = qz_err_field_raw(off, "name", 4);
    if (nr != UNDEF) {
        JSValue tv = qz_tojs(ctx, nr);
        nm = JS_ToString(ctx, tv);
        JS_FreeValue(ctx, tv);
    } else {
        int32_t cid = 0;
        memcpy(&cid, (const void *)(uintptr_t)off, 4);
        const char *bp = qz_clsmeta_err_builtin(cid);
        nm = JS_NewString(ctx, bp ? bp : "Error");
    }
    if (JS_IsException(nm)) { JS_FreeValue(ctx, JS_GetException(ctx)); nm = JS_NewString(ctx, "Error"); }
    JSValue msg = JS_UNDEFINED;
    int64_t mr = qz_err_field_raw(off, "message", 7);
    if (mr != UNDEF) {
        JSValue tv = qz_tojs(ctx, mr);
        msg = JS_ToString(ctx, tv);
        JS_FreeValue(ctx, tv);
    } else {
        msg = JS_NewString(ctx, "");
    }
    if (JS_IsException(msg)) { JS_FreeValue(ctx, JS_GetException(ctx)); msg = JS_NewString(ctx, ""); }
    size_t nlen = 0, mlen = 0;
    const char *ns = JS_ToCStringLen(ctx, &nlen, nm);
    const char *ms = JS_ToCStringLen(ctx, &mlen, msg);
    JSValue res;
    if (ns && ms && mlen > 0) {
        char *buf = (char *)malloc(nlen + 2 + mlen);
        if (buf) {
            memcpy(buf, ns, nlen); buf[nlen] = ':'; buf[nlen + 1] = ' ';
            memcpy(buf + nlen + 2, ms, mlen);
            res = JS_NewStringLen(ctx, buf, nlen + 2 + mlen);
            free(buf);
        } else res = JS_NewString(ctx, "Error");
    } else if (ns) res = JS_NewStringLen(ctx, ns, nlen);
    else res = JS_NewString(ctx, "Error");
    if (ns) JS_FreeCString(ctx, ns);
    if (ms) JS_FreeCString(ctx, ms);
    JS_FreeValue(ctx, nm); JS_FreeValue(ctx, msg);
    return res;
}

static JSValue qz_err_stack_get_js(JSContext *ctx, uint32_t off)
{
    if (!qz_err_stack_active(off)) return JS_UNDEFINED;
    qz_pmeta_t *m = qz_pmeta_find(off, "stack", 5);
    if (m && m->is_acc == 2 && m->stack_set) return qz_tojs(ctx, m->stack_val);
    JSValue res = qz_err_stack_compute(ctx, off);
    if (!JS_IsException(res)) {
        int64_t th = qz_ret(ctx, res);
        m = qz_pmeta_upsert(off, "stack", 5);
        if (m) {
            if (m->is_acc != 2) { m->enumerable = 0; m->configurable = 1; }
            m->is_acc = 2; m->has_extra = 0; m->get_clo = 0; m->set_clo = 0;
            m->stack_set = 1; m->stack_val = th;
        }
    } else JS_FreeValue(ctx, JS_GetException(ctx));
    return res;
}

static int qz_err_stack_set_tagged(uint32_t off, int64_t val)
{
    if (!qz_err_stack_active(off)) return 0;
    qz_pmeta_t *m = qz_pmeta_upsert(off, "stack", 5);
    if (!m) return 0;
    if (m->is_acc != 2) { m->enumerable = 0; m->configurable = 1; }
    m->is_acc = 2; m->has_extra = 0; m->get_clo = 0; m->set_clo = 0;
    m->stack_set = 1; m->stack_val = val;
    return 1;
}

static int qz_err_stack_set_js(JSContext *ctx, uint32_t off, JSValue v)
{
    if (!qz_err_stack_active(off)) return 0;
    int64_t th = qz_ret(ctx, v);
    return qz_err_stack_set_tagged(off, th);
}

static void qz_err_stack_delete_mark(uint32_t off)
{
    if (!qz_err_inst_off(off)) return;
    qz_pmeta_t *m = qz_pmeta_upsert(off, "stack", 5);
    if (!m) return;
    m->is_acc = 3; m->get_clo = 0; m->set_clo = 0; m->has_extra = 0;
    m->stack_set = 0; m->val = (int64_t)0x7FF9000000000000ULL;
}

typedef struct {
    int exists;
    int is_acc;
    int writable;
    int enumerable;
    int configurable;
    int in_slot;
    uint32_t foff;
    int64_t raw;
    int64_t val;
    qz_pmeta_t *pm;
} qz_mem_state_t;

/* 读取块内属性当前有效状态（pmeta 属性 + 字段槽 + 显式键名单 + 冻结/密封标志）。 */
static int qz_mem_state(JSContext *ctx, int64_t target, uint32_t off, const char *name, size_t nlen, qz_mem_state_t *st)
{
    memset(st, 0, sizeof(*st));
    st->writable = st->enumerable = st->configurable = 1;
    st->raw = (int64_t)0x7FF9000000000000ULL;
    st->val = st->raw;
    int32_t fi = qz_field_index_named(name, nlen);
    if (fi >= 0) {
        int32_t sz = 0;
        memcpy(&sz, (const void *)(uintptr_t)(off + 4), 4);
        uint32_t foff = (uint32_t)(fi + 1) * 8u;
        if (foff + 8u <= (uint32_t)sz) {
            st->in_slot = 1; st->foff = foff;
            memcpy(&st->raw, (const void *)(uintptr_t)(off + foff), 8);
        }
    }
    st->pm = qz_pmeta_find(off, name, nlen);
    int is_inst = (((uint64_t)target >> 48) == 0x7FFEu);
    int stack_active = is_inst && nlen == 5 && memcmp(name, "stack", 5) == 0 && qz_err_stack_active(off);
    int listed = 0;
    { JSValue mo = qz_tojs(ctx, target);
      if (JS_IsObject(mo)) listed = qz_pojo_key_listed(ctx, mo, name, nlen);
      JS_FreeValue(ctx, mo); }
    int pm_live = st->pm && !(st->pm->is_acc == 3);
    st->exists = (pm_live && (st->pm->is_acc == 1 || st->pm->is_acc == 2 || st->pm->has_extra)) ||
                 (st->in_slot && st->raw != (int64_t)0x7FF9000000000000ULL) || listed || stack_active;
    if (!st->exists) return 0;
    if (stack_active && !pm_live) {
        st->is_acc = 1; st->writable = 0; st->enumerable = 0; st->configurable = 1;
        st->val = st->raw;
    } else if (pm_live) {
        st->is_acc = (st->pm->is_acc == 1 || st->pm->is_acc == 2);
        st->writable = st->is_acc ? 0 : st->pm->writable;
        st->enumerable = st->pm->enumerable;
        st->configurable = st->pm->configurable;
        if (st->pm->has_extra) st->val = st->pm->val;
        else if (st->in_slot && st->raw != (int64_t)0x7FF9000000000000ULL) st->val = st->raw;
        else st->val = st->is_acc ? (int64_t)0x7FF9000000000000ULL : st->raw;
    } else {
        st->is_acc = 0; st->writable = 1; st->enumerable = 1; st->configurable = 1;
        st->val = (st->in_slot && st->raw != (int64_t)0x7FF9000000000000ULL) ? st->raw : (int64_t)0x7FF9000000000000ULL;
    }
    int flags = qz_pojo_flags(off);
    if (flags & (QZ_POJO_FROZEN | QZ_POJO_SEALED)) st->configurable = 0;
    if (flags & QZ_POJO_FROZEN) { if (!st->is_acc) st->writable = 0; }
    return 1;
}

static int qz_err_stack_set_data(uint32_t off, int64_t val)
{
    if (!qz_err_inst_off(off)) return 0;
    int32_t fi = qz_field_index_named("stack", 5);
    if (fi >= 0) {
        int32_t sz = 0; memcpy(&sz, (const void *)(uintptr_t)(off + 4), 4);
        uint32_t foff = (uint32_t)(fi + 1) * 8u;
        if (foff + 8u <= (uint32_t)sz) {
            int64_t u = (int64_t)0x7FF9000000000000ULL;
            memcpy((void *)(uintptr_t)(off + foff), &u, 8);
        }
    }
    qz_pmeta_t *m = qz_pmeta_upsert(off, "stack", 5);
    if (!m) return 0;
    m->is_acc = 0; m->has_extra = 1; m->val = val;
    m->enumerable = 1; m->writable = 1; m->configurable = 1;
    m->get_clo = 0; m->set_clo = 0; m->stack_set = 0;
    return 1;
}

static JSValue qz_stack_cfunc_get(JSContext *ctx, JSValueConst this_val, int argc,
                                  JSValueConst *argv, int magic, JSValueConst *func_data)
{
    (void)this_val; (void)argc; (void)argv; (void)magic;
    int32_t off = 0;
    JS_ToInt32(ctx, &off, func_data[0]);
    return off > 0 ? qz_err_stack_get_js(ctx, (uint32_t)off) : JS_UNDEFINED;
}

static JSValue qz_stack_cfunc_set(JSContext *ctx, JSValueConst this_val, int argc,
                                  JSValueConst *argv, int magic, JSValueConst *func_data)
{
    (void)this_val; (void)magic;
    int32_t off = 0;
    JS_ToInt32(ctx, &off, func_data[0]);
    if (off > 0 && argc > 0 && qz_err_stack_active((uint32_t)off))
        qz_err_stack_set_js(ctx, (uint32_t)off, argv[0]);
    return JS_UNDEFINED;
}

static int qz_pojo_put_stack_accessor(JSContext *ctx, JSValue o, uint32_t off,
                                      int enumerable, int configurable)
{
    JSValue data[1] = { JS_NewInt32(ctx, (int32_t)off) };
    JSValue g = JS_NewCFunctionData(ctx, qz_stack_cfunc_get, 0, 0, 1, data);
    JSValue s = JS_NewCFunctionData(ctx, qz_stack_cfunc_set, 1, 0, 1, data);
    if (JS_IsException(g) || JS_IsException(s)) {
        if (JS_IsException(g)) JS_FreeValue(ctx, JS_GetException(ctx)); else JS_FreeValue(ctx, g);
        if (JS_IsException(s)) JS_FreeValue(ctx, JS_GetException(ctx)); else JS_FreeValue(ctx, s);
        return -1;
    }
    JSAtom a = JS_NewAtomLen(ctx, "stack", 5);
    int flags = (enumerable ? JS_PROP_ENUMERABLE : 0) | (configurable ? JS_PROP_CONFIGURABLE : 0);
    int rc = JS_DefinePropertyGetSet(ctx, o, a, g, s, flags);
    JS_FreeAtom(ctx, a);
    if (rc < 0) { JS_FreeValue(ctx, JS_GetException(ctx)); return -1; }
    return 0;
}

/* 已有缓存对象时只更新值（保留 Seal/Freeze 后的 attrs）；否则按元数据 attrs 定义。 */
static int qz_pojo_put_prop(JSContext *ctx, JSValue o, const char *name, size_t nlen,
                            JSValue v, const qz_pmeta_t *m)
{
    JSAtom a = JS_NewAtomLen(ctx, name, nlen);
    int rc;
    int has = JS_GetOwnProperty(ctx, NULL, o, a);
    if (has > 0) {
        rc = JS_SetProperty(ctx, o, a, v);
        if (rc < 0) { JS_FreeValue(ctx, JS_GetException(ctx)); rc = 0; }   /* 非可写旧属性：保留旧值 */
    } else {
        int flags = m ? ((m->enumerable ? JS_PROP_ENUMERABLE : 0) |
                         (m->writable ? JS_PROP_WRITABLE : 0) |
                         (m->configurable ? JS_PROP_CONFIGURABLE : 0))
                      : (JS_PROP_ENUMERABLE | JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        rc = JS_DefinePropertyValue(ctx, o, a, v, flags);
        if (rc < 0) { JS_FreeValue(ctx, JS_GetException(ctx)); rc = -1; }
    }
    JS_FreeAtom(ctx, a);
    return rc;
}

/* 恢复为 JS 函数的闭包句柄（0x7FFF）→ 原闭包偏移；用于从物化描述符里取回 accessor 闭包。 */
static int32_t qz_closure_off_from_js(JSValue fn)
{
    if (JS_VALUE_GET_TAG(fn) != JS_TAG_OBJECT) return -1;
    void *p = JS_VALUE_GET_PTR(fn);
    for (uint32_t i = 0; i < g_clo_count; i++)
        if (JS_VALUE_GET_TAG(g_clo_cache[i]) == JS_TAG_OBJECT && JS_VALUE_GET_PTR(g_clo_cache[i]) == p)
            return (int32_t)g_clo_off[i];
    return -1;
}

/* 把 JS 函数值（物化的闭包或宿主函数）转成访问器表引用；undefined → 0。 */
static int64_t qz_acc_ref_from_js(JSContext *ctx, JSValue fn)
{
    if (JS_IsUndefined(fn)) return 0;
    if (!JS_IsFunction(ctx, fn)) return 0;
    int32_t off = qz_closure_off_from_js(fn);
    if (off >= 0) return ((int64_t)0x7FFF << 48) | (uint32_t)off;
    return qz_ret(ctx, fn);   /* 宿主函数：句柄表引用（qz_ret 内部复制） */
}

static int qz_pojo_put_accessor(JSContext *ctx, JSValue o, const char *name, size_t nlen,
                                const qz_pmeta_t *m)
{
    if (m->is_acc == 2) return qz_pojo_put_stack_accessor(ctx, o, m->off, m->enumerable, m->configurable);
    JSValue g = JS_UNDEFINED, s = JS_UNDEFINED;
    if (m->get_clo) {
        if (((uint64_t)m->get_clo >> 48) == 0x7FFF) g = qz_closure_materialize(ctx, (uint32_t)m->get_clo);
        else { g = qz_tojs(ctx, m->get_clo); if (!JS_IsFunction(ctx, g)) { JS_FreeValue(ctx, g); g = JS_UNDEFINED; } }
    }
    if (m->set_clo) {
        if (((uint64_t)m->set_clo >> 48) == 0x7FFF) s = qz_closure_materialize(ctx, (uint32_t)m->set_clo);
        else { s = qz_tojs(ctx, m->set_clo); if (!JS_IsFunction(ctx, s)) { JS_FreeValue(ctx, s); s = JS_UNDEFINED; } }
    }
    JSAtom a = JS_NewAtomLen(ctx, name, nlen);
    int flags = (m->enumerable ? JS_PROP_ENUMERABLE : 0) | (m->configurable ? JS_PROP_CONFIGURABLE : 0);
    int rc = JS_DefinePropertyGetSet(ctx, o, a, g, s, flags);   /* 接管 g/s 所有权 */
    JS_FreeAtom(ctx, a);
    if (rc < 0) { JS_FreeValue(ctx, JS_GetException(ctx)); return -1; }
    return 0;
}

static int64_t qz_pmeta_invoke_acc(JSContext *ctx, int64_t recv, const qz_pmeta_t *m, int is_set, int64_t val)
{
    int64_t ref = is_set ? m->set_clo : m->get_clo;
    if (!ref) return QZ_UNDEF_HANDLE;
    if (((uint64_t)ref >> 48) == 0x7FFF)
        return qz_guest_closure_call(ref, is_set ? val : 0, 0, 0, 0, QZ_UNDEF_HANDLE, recv);
    JSValue fn = qz_tojs(ctx, ref);
    if (!JS_IsFunction(ctx, fn)) { JS_FreeValue(ctx, fn); return QZ_UNDEF_HANDLE; }
    JSValue self = qz_tojs(ctx, recv), arg = qz_tojs(ctx, val), r;
    if (is_set) r = JS_Call(ctx, fn, self, 1, &arg);
    else r = JS_Call(ctx, fn, self, 0, NULL);
    int64_t out = QZ_UNDEF_HANDLE;
    if (JS_IsException(r)) qz_set_throw(ctx, JS_GetException(ctx));
    else out = qz_ret(ctx, r);
    JS_FreeValue(ctx, r); JS_FreeValue(ctx, arg); JS_FreeValue(ctx, self); JS_FreeValue(ctx, fn);
    return out;
}

static int64_t qz_symprop_invoke_acc(JSContext *ctx, int64_t recv, const qz_symprop_t *m, int is_set, int64_t val)
{
    int64_t ref = is_set ? m->set_clo : m->get_clo;
    if (!ref) return QZ_UNDEF_HANDLE;
    if (((uint64_t)ref >> 48) == 0x7FFF)
        return qz_guest_closure_call(ref, is_set ? val : 0, 0, 0, 0, QZ_UNDEF_HANDLE, recv);
    JSValue fn = qz_tojs(ctx, ref);
    if (!JS_IsFunction(ctx, fn)) { JS_FreeValue(ctx, fn); return QZ_UNDEF_HANDLE; }
    JSValue self = qz_tojs(ctx, recv), arg = qz_tojs(ctx, val), r;
    if (is_set) r = JS_Call(ctx, fn, self, 1, &arg);
    else r = JS_Call(ctx, fn, self, 0, NULL);
    int64_t out = QZ_UNDEF_HANDLE;
    if (JS_IsException(r)) qz_set_throw(ctx, JS_GetException(ctx));
    else out = qz_ret(ctx, r);
    JS_FreeValue(ctx, r); JS_FreeValue(ctx, arg); JS_FreeValue(ctx, self); JS_FreeValue(ctx, fn);
    return out;
}

static int qz_pojo_put_symprop(JSContext *ctx, JSValue o, const qz_symprop_t *m, int flags)
{
    int frozen = !!(flags & QZ_POJO_FROZEN);
    int sealed = frozen || !!(flags & QZ_POJO_SEALED);
    int en = m->enumerable;
    int cf = m->configurable && !sealed;
    JSAtom a = JS_ValueToAtom(ctx, m->key);
    if (a == JS_ATOM_NULL) { JS_FreeValue(ctx, JS_GetException(ctx)); return 0; }
    int rc;
    if (m->is_acc) {
        JSValue g = JS_UNDEFINED, s = JS_UNDEFINED;
        if (m->get_clo) {
            if (((uint64_t)m->get_clo >> 48) == 0x7FFF) g = qz_closure_materialize(ctx, (uint32_t)m->get_clo);
            else { g = qz_tojs(ctx, m->get_clo); if (!JS_IsFunction(ctx, g)) { JS_FreeValue(ctx, g); g = JS_UNDEFINED; } }
        }
        if (m->set_clo) {
            if (((uint64_t)m->set_clo >> 48) == 0x7FFF) s = qz_closure_materialize(ctx, (uint32_t)m->set_clo);
            else { s = qz_tojs(ctx, m->set_clo); if (!JS_IsFunction(ctx, s)) { JS_FreeValue(ctx, s); s = JS_UNDEFINED; } }
        }
        rc = JS_DefinePropertyGetSet(ctx, o, a, g, s,
            (en ? JS_PROP_ENUMERABLE : 0) | (cf ? JS_PROP_CONFIGURABLE : 0));
        if (rc < 0) { JS_FreeValue(ctx, JS_GetException(ctx)); }
    } else {
        JSValue v = qz_tojs(ctx, m->val);
        int fl = (en ? JS_PROP_ENUMERABLE : 0) |
                 ((m->writable && !frozen) ? JS_PROP_WRITABLE : 0) |
                 (cf ? JS_PROP_CONFIGURABLE : 0);
        rc = JS_DefinePropertyValue(ctx, o, a, v, fl);
        if (rc < 0) { JS_FreeValue(ctx, JS_GetException(ctx)); }
    }
    JS_FreeAtom(ctx, a);
    return 0;
}

static int qz_pojo_fill_syms(JSContext *ctx, JSValue o, uint32_t off)
{
    int flags = qz_pojo_flags(off);
    for (uint32_t i = 0; i < g_symprop_n; i++)
        if (g_symprops[i].off == off) qz_pojo_put_symprop(ctx, o, &g_symprops[i], flags);
    return 0;
}

static int qz_pojo_fill_field(JSContext *ctx, JSValue o, uint32_t off, int32_t sz,
                              const char *name, uint32_t nlen, uint32_t foff)
{
    (void)sz;
    const qz_pmeta_t *m = qz_pmeta_find(off, name, nlen);
    if (m && (m->is_acc || m->has_extra)) return 0;
    int64_t raw = 0;
    memcpy(&raw, (const void *)(uintptr_t)(off + foff), 8);
    int is_undef = raw == (int64_t)0x7FF9000000000000ULL;
    JSValue v = is_undef ? JS_UNDEFINED : qz_tojs(ctx, raw);
    return qz_pojo_put_prop(ctx, o, name, nlen, v, m) < 0 ? -1 : 0;
}

static void qz_mem_assign_sym(JSContext *ctx, int64_t target, uint32_t off, JSValue key, int64_t tv)
{
    qz_sym_state_t st; qz_symprop_state(off, key, &st);
    if (st.exists) {
        if (st.is_acc) {
            qz_symprop_t *rec = qz_symprop_find(off, key);
            if (!st.set_clo) {
                qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot set property which has only a getter"));
                return;
            }
            qz_symprop_invoke_acc(ctx, target, rec, 1, tv);
            return;
        }
        if (!st.writable) {
            qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot assign to read only property"));
            return;
        }
        qz_symprop_t *rec = qz_symprop_find(off, key);
        if (rec) rec->val = tv;
        return;
    }
    int fl = qz_pojo_flags(off);
    if (fl & (QZ_POJO_FROZEN | QZ_POJO_SEALED | QZ_POJO_NONEXT)) {
        qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot add property, object is not extensible"));
        return;
    }
    qz_symprop_t *rec = qz_symprop_upsert(ctx, off, key);
    if (rec) {
        rec->is_acc = 0; rec->val = tv;
        rec->enumerable = 1; rec->writable = 1; rec->configurable = 1;
    }
}

static void qz_mem_assign_string(JSContext *ctx, int64_t target, uint32_t off,
                                 const char *name, size_t nlen, int64_t tv)
{
    qz_mem_state_t st;
    int exists = qz_mem_state(ctx, target, off, name, nlen, &st);
    if (exists) {
        if (st.is_acc) {
            if (!st.pm || !st.pm->set_clo) {
                qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot set property which has only a getter"));
                return;
            }
            qz_pmeta_invoke_acc(ctx, target, st.pm, 1, tv);
            return;
        }
        if (!st.writable) {
            qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot assign to read only property '%s'", name));
            return;
        }
    } else {
        int fl = qz_pojo_flags(off);
        if (fl & (QZ_POJO_FROZEN | QZ_POJO_SEALED | QZ_POJO_NONEXT)) {
            qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot add property %s, object is not extensible", name));
            return;
        }
    }
    int32_t fi = qz_field_index_named(name, nlen);
    int inSlot = 0; uint32_t foff = 0;
    if (fi >= 0) {
        int32_t sz = 0; memcpy(&sz, (const void *)(uintptr_t)(off + 4), 4);
        foff = (uint32_t)(fi + 1) * 8u;
        if (foff + 8u <= (uint32_t)sz) inSlot = 1;
    }
    qz_pmeta_t *pm = qz_pmeta_find(off, name, nlen);
    if (pm && pm->is_acc == 3) {   /* delete 墓碑后再赋值 = 新建可枚举数据属性 */
        pm->is_acc = 0; pm->has_extra = 0;
        pm->writable = 1; pm->enumerable = 1; pm->configurable = 1;
    }
    if (inSlot) {
        memcpy((void *)(uintptr_t)(off + foff), &tv, 8);
        if (pm) { pm->has_extra = 0; pm->val = (int64_t)0x7FF9000000000000ULL; }
        else if (tv == (int64_t)0x7FF9000000000000ULL) {
            qz_pmeta_t *m = qz_pmeta_upsert(off, name, nlen);
            if (m) { m->has_extra = 1; m->val = tv; }
        }
    } else {
        qz_pmeta_t *m = pm ? pm : qz_pmeta_upsert(off, name, nlen);
        if (m) { m->is_acc = 0; m->has_extra = 1; m->val = tv; }
    }
    if (!exists) {
        JSValue mo = qz_tojs(ctx, target);
        if (JS_IsObject(mo)) qz_note_key(ctx, mo, name, nlen);
        JS_FreeValue(ctx, mo);
    }
}

static void qz_mem_assign_atom(JSContext *ctx, int64_t target, uint32_t off, JSAtom atom, JSValue val)
{
    int64_t tv = qz_ret(ctx, val);
    JSValue kv = JS_AtomToValue(ctx, atom);
    if (JS_IsSymbol(kv)) qz_mem_assign_sym(ctx, target, off, kv, tv);
    else {
        size_t klen = 0;
        const char *ks = JS_AtomToCStringLen(ctx, &klen, atom);
        if (ks) { qz_mem_assign_string(ctx, target, off, ks, klen, tv); JS_FreeCString(ctx, ks); }
    }
    JS_FreeValue(ctx, kv);
}

/* 把块内字段槽灌进已有 JS 对象。返回 0 成功，-1 失败（异常已清理）。
 * 先按显式键名单（插入序）建属性，再补未登记但有值的槽：Object.keys 顺序才符合 JS。 */
static int qz_pojo_fill_props(JSContext *ctx, JSValue o, uint32_t off, int32_t sz, int is_inst)
{
    if (!(g_fields_base && sz > 8)) return qz_pojo_fill_syms(ctx, o, off);
    const unsigned char *b = (const unsigned char *)(uintptr_t)g_fields_base;
    int32_t count = 0;
    memcpy(&count, b, 4);
    if (is_inst && qz_err_stack_active(off)) {
        const qz_pmeta_t *sm = qz_pmeta_find(off, "stack", 5);
        int en = sm ? sm->enumerable : 0;
        int cf = sm ? sm->configurable : 1;
        if (qz_pojo_put_stack_accessor(ctx, o, off, en, cf) < 0) return -1;
    }
    JSValue keys = qz_pojo_keys_get(ctx, o);
    if (JS_IsException(keys)) { JS_FreeValue(ctx, JS_GetException(ctx)); keys = JS_UNDEFINED; }
    if (JS_IsArray(keys)) {
        JSValue lv = JS_GetPropertyStr(ctx, keys, "length");
        double f = 0; JS_ToFloat64(ctx, &f, lv);
        JS_FreeValue(ctx, lv);
        uint32_t kn = (uint32_t)f;
        for (uint32_t k = 0; k < kn; k++) {
            JSValue e = JS_GetPropertyUint32(ctx, keys, k);
            size_t elen = 0;
            const char *es = JS_ToCStringLen(ctx, &elen, e);
            if (es) {
                if (elen > 0 && es[0] == '#') { JS_FreeCString(ctx, es); JS_FreeValue(ctx, e); continue; }
                const qz_pmeta_t *am = qz_pmeta_find(off, es, elen);
                if (am && am->is_acc == 3) { JS_FreeCString(ctx, es); JS_FreeValue(ctx, e); continue; }
                if (am && (am->is_acc == 1 || am->is_acc == 2)) {
                    int arc = 0;
                    if (am->is_acc == 1 || !(elen == 5 && memcmp(es, "stack", 5) == 0))
                        arc = qz_pojo_put_accessor(ctx, o, es, elen, am);
                    JS_FreeCString(ctx, es); JS_FreeValue(ctx, e);
                    if (arc < 0) { JS_FreeValue(ctx, keys); return -1; }
                    continue;
                }
            }
            int matched = 0;
            for (int32_t i = 0; i < count && es; i++) {
                uint32_t noff, nlen;
                memcpy(&noff, b + 4 + i * 8, 4);
                memcpy(&nlen, b + 8 + i * 8, 4);
                if (nlen != elen || memcmp((const void *)(uintptr_t)noff, es, nlen) != 0) continue;
                matched = 1;
                uint32_t foff = (uint32_t)(i + 1) * 8;
                if (foff + 8 <= (uint32_t)sz && qz_pojo_fill_field(ctx, o, off, sz, es, (uint32_t)elen, foff) < 0) {
                    JS_FreeCString(ctx, es); JS_FreeValue(ctx, e); JS_FreeValue(ctx, keys);
                    return -1;
                }
                break;
            }
            if (!matched && es) {   /* 非字段名 extra（defineProperty 运行期键） */
                const qz_pmeta_t *m = qz_pmeta_find(off, es, elen);
                if (m && m->has_extra) {
                    JSValue xv = (m->val == (int64_t)0x7FF9000000000000ULL) ? JS_UNDEFINED : qz_tojs(ctx, m->val);
                    if (qz_pojo_put_prop(ctx, o, es, elen, xv, m) < 0) {
                        JS_FreeCString(ctx, es); JS_FreeValue(ctx, e); JS_FreeValue(ctx, keys);
                        return -1;
                    }
                }
            }
            JS_FreeCString(ctx, es);
            JS_FreeValue(ctx, e);
        }
    }
    JS_FreeValue(ctx, keys);
    for (int32_t i = 0; i < count; i++) {
        uint32_t noff, nlen;
        memcpy(&noff, b + 4 + i * 8, 4);
        memcpy(&nlen, b + 8 + i * 8, 4);
        if (nlen == 5 && memcmp((const void *)(uintptr_t)noff, "__cls", 5) == 0) continue;  /* 头槽不是属性 */
        if (nlen > 0 && *(const char *)(uintptr_t)noff == '#') continue;   /* 私有字段不进反射面 */
        uint32_t foff = (uint32_t)(i + 1) * 8;
        if (foff + 8 > (uint32_t)sz) continue;
        int64_t raw = 0;
        memcpy(&raw, (const void *)(uintptr_t)(off + foff), 8);
        if (is_inst && nlen == 5 && memcmp((const void *)(uintptr_t)noff, "stack", 5) == 0 && qz_err_stack_active(off)) continue;
        { const qz_pmeta_t *fm = qz_pmeta_find(off, (const char *)(uintptr_t)noff, nlen);
          if (fm && (fm->is_acc || fm->has_extra)) continue; }
        if (raw == (int64_t)0x7FF9000000000000ULL && !qz_pmeta_find(off, (const char *)(uintptr_t)noff, nlen)) continue;   /* 显式 undefined 已在名单 pass 建过 */
        if (qz_pojo_fill_field(ctx, o, off, sz, (const char *)(uintptr_t)noff, nlen, foff) < 0) return -1;
    }
    for (uint32_t i = 0; i < g_pmeta_n; i++) {   /* 非字段名 extra 值 */
        qz_pmeta_t *m = &g_pmeta[i];
        if (m->off != off || !m->has_extra || m->is_acc) continue;
        if (m->nlen > 0 && m->name[0] == '#') continue;
        JSValue xv = (m->val == (int64_t)0x7FF9000000000000ULL) ? JS_UNDEFINED : qz_tojs(ctx, m->val);
        if (qz_pojo_put_prop(ctx, o, m->name, m->nlen, xv, m) < 0) return -1;
    }
    return qz_pojo_fill_syms(ctx, o, off);
}

/* 清空缓存对象自有可枚举字符串属性（刷新前的旧布局/旧值必须消失）。 */
static int qz_pojo_clear_props(JSContext *ctx, JSValue o)
{
    JSPropertyEnum *tab = NULL;
    uint32_t n = 0;
    if (JS_GetOwnPropertyNames(ctx, &tab, &n, o, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK) < 0) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return -1;
    }
    int ok = 0;
    JSAtom keysAtom = qz_pojo_keys_atom(ctx);
    for (uint32_t i = 0; i < n; i++) {
        if (keysAtom != JS_ATOM_NULL && tab[i].atom == keysAtom) {
            JS_FreeAtom(ctx, tab[i].atom);
            continue;   /* 保留隐藏键序名单，跨缓存刷新延续插入序 */
        }
        if (ok == 0) {
            int del = JS_DeleteProperty(ctx, o, tab[i].atom, 0);
            if (del < 0) { JS_FreeValue(ctx, JS_GetException(ctx)); ok = -1; }
            else if (del == 0) ok = -1;   /* 不可配置属性删不掉 → 缓存必须重建 */
        }
        JS_FreeAtom(ctx, tab[i].atom);
    }
    js_free(ctx, tab);
    return ok;
}

/* 物化：块内每个字段槽 → JS 对象属性。属性顺序 = g_fields_base 的全局顺序
 * （emitter fieldMap 冻结序），足以支撑 Object.keys/JSON.stringify。*/
static JSValue qz_class_proto_obj(JSContext *ctx, int32_t clsId);
static int qz_inst_obj_set_proto(JSContext *ctx, JSValue o, uint32_t off)
{
    int32_t clsId = 0;
    memcpy(&clsId, (const void *)(uintptr_t)off, 4);
    JSValue proto = qz_class_proto_obj(ctx, clsId);
    int rc = JS_SetPrototype(ctx, o, proto);
    JS_FreeValue(ctx, proto);
    return rc;
}

static JSValue qz_pojo_materialize(JSContext *ctx, uint32_t off, int is_inst)
{
    int32_t sz = 0;
    memcpy(&sz, (const void *)(uintptr_t)(off + 4), 4);
    int flags = qz_pojo_flags(off);
    int fFrozen = !!(flags & QZ_POJO_FROZEN), fSealed = !!(flags & QZ_POJO_SEALED), fNonext = !!(flags & QZ_POJO_NONEXT);
    uint64_t sig = fFrozen ? qz_pojo_sig(off, sz) : 0;
    int wantState = fFrozen ? 1 : (fSealed ? 2 : (fNonext ? 3 : 0));
    int hit = -1;
    JSValue carryKeys = JS_UNDEFINED;
    for (int i = 0; i < g_pojo_cache_n; i++) {
        if (g_pojo_cache[i].off == off) { hit = i; break; }
    }
    if (hit >= 0) {
        JSValue cached = g_pojo_cache[hit].js;
        int st = g_pojo_cache[hit].state;
        if (st == 4) return JS_DupValue(ctx, cached);   /* 正在填充（自引用/环）→ 返回同一部分对象 */
        g_pojo_cache[hit].is_inst = is_inst;
        if (is_inst) qz_inst_obj_set_proto(ctx, cached, off);
        g_pojo_cache[hit].state = 4;   /* 本次填充期间递归物化同一对象直接复用 */
        if (wantState == 0) {
            if (st == 0 && qz_pojo_clear_props(ctx, cached) == 0 &&
                qz_pojo_fill_props(ctx, cached, off, sz, is_inst) == 0) {
                g_pojo_cache[hit].state = 0;
                g_pojo_cache[hit].sz = sz;
                return JS_DupValue(ctx, cached);
            }
        } else if (wantState == 1) {
            if (st == 1) {
                if (g_pojo_cache[hit].sig == sig && g_pojo_cache[hit].sz == sz) {
                    g_pojo_cache[hit].state = 1;
                    return JS_DupValue(ctx, cached);
                }
            } else if (st == 0) {
                if (qz_pojo_clear_props(ctx, cached) == 0 &&
                    qz_pojo_fill_props(ctx, cached, off, sz, is_inst) == 0) {
                    JS_FreezeObject(ctx, cached);
                    g_pojo_cache[hit].state = 1;
                    g_pojo_cache[hit].sig = sig;
                    g_pojo_cache[hit].sz = sz;
                    return JS_DupValue(ctx, cached);
                }
            }
        } else if (wantState == 2) {
            if (st == 2) {
                if (qz_pojo_fill_props(ctx, cached, off, sz, is_inst) == 0) {
                    g_pojo_cache[hit].state = 2;
                    g_pojo_cache[hit].sz = sz;
                    return JS_DupValue(ctx, cached);
                }
            } else if (st == 0) {
                if (qz_pojo_clear_props(ctx, cached) == 0 &&
                    qz_pojo_fill_props(ctx, cached, off, sz, is_inst) == 0) {
                    JS_SealObject(ctx, cached);
                    g_pojo_cache[hit].state = 2;
                    g_pojo_cache[hit].sz = sz;
                    return JS_DupValue(ctx, cached);
                }
            }
        } else { /* 仅 preventExtensions：保持既有属性可配置/可写 */
            if (st == 3) {
                if (qz_pojo_fill_props(ctx, cached, off, sz, is_inst) == 0) {
                    g_pojo_cache[hit].state = 3;
                    g_pojo_cache[hit].sz = sz;
                    return JS_DupValue(ctx, cached);
                }
            } else if (st == 0) {
                if (qz_pojo_fill_props(ctx, cached, off, sz, is_inst) == 0) {
                    JS_PreventExtensions(ctx, cached);
                    g_pojo_cache[hit].state = 3;
                    g_pojo_cache[hit].sz = sz;
                    return JS_DupValue(ctx, cached);
                }
            }
        }
        carryKeys = qz_pojo_keys_get(ctx, g_pojo_cache[hit].js);
        qz_pojo_cache_evict(ctx, hit);
    }
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o)) { JS_FreeValue(ctx, carryKeys); return o; }
    if (is_inst) qz_inst_obj_set_proto(ctx, o, off);
    if (JS_IsArray(carryKeys)) qz_pojo_keys_define(ctx, o, carryKeys);
    else JS_FreeValue(ctx, carryKeys);
    if (g_pojo_cache_n >= QZ_POJO_CACHE_MAX) qz_pojo_cache_clear(ctx);
    int slot = g_pojo_cache_n++;
    g_pojo_cache[slot].off = off;
    g_pojo_cache[slot].sz = sz;
    g_pojo_cache[slot].state = 4;   /* 填充中：递归物化同一对象（自引用）直接复用 */
    g_pojo_cache[slot].is_inst = is_inst;
    g_pojo_cache[slot].sig = sig;
    g_pojo_cache[slot].js = JS_DupValue(ctx, o);
    if (qz_pojo_fill_props(ctx, o, off, sz, is_inst) < 0) {
        qz_pojo_cache_evict(ctx, slot);
        JS_FreeValue(ctx, o);
        return JS_NewObject(ctx);
    }
    int state = wantState;
    if (fFrozen) JS_FreezeObject(ctx, o);
    else if (fSealed) JS_SealObject(ctx, o);
    else if (fNonext) JS_PreventExtensions(ctx, o);
    g_pojo_cache[slot].state = state;
    g_pojo_cache[slot].sz = sz;
    g_pojo_cache[slot].sig = sig;
    return o;
}

/* ── 数组往返：tagged 数组句柄 ↔ JS 数组 ──────────────────────────────
 * method_call 把数组交给 JS 内建（reverse/sort/splice/push…）后必须把结果
 * **写回 wasm 内存**，否则 `a.reverse()` 这类原地变异对后续 `a[0]` 不可见
 * （静默错值）。缓存保证同一句柄在同一轮转换里复用同一个 JS 数组（别名语义）。*/
#define QZ_ARR_CACHE_MAX 256
static struct { uint32_t off; JSValue js; } g_arr_cache[QZ_ARR_CACHE_MAX];
static int g_arr_cache_n = 0;

/* arr_writeback(aoff, arr)：把 JS 数组内容写回 wasm 内存数组。
 * 数组布局 [len:i32][cap:i32][dataOff:i32][pad:i32] + data 块（elem i64×cap）。
 * push/splice 等增长型方法会改变长度——必须同步写回 len/cap 并在容量不足时
 * 换新 data 块，否则 wasm 侧看不到新元素（静默错值；对齐宿主 arrSetInPlace）。*/
static void qz_arr_writeback(uint32_t aoff, JSValue arr)
{
    int32_t alen = 0, cap = 0, dataOff = 0;
    memcpy(&alen, (const void *)(uintptr_t)aoff, 4);
    memcpy(&cap, (const void *)(uintptr_t)(aoff + 4), 4);
    memcpy(&dataOff, (const void *)(uintptr_t)(aoff + 8), 4);
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    JSValue lv = JS_GetPropertyStr(ctx, arr, "length");
    int32_t jlen = 0; JS_ToInt32(ctx, &jlen, lv); JS_FreeValue(ctx, lv);
    (void)alen;
    if (jlen < 0) jlen = 0;
    if (jlen > cap) {
        /* 容量不足：换新 data 块（同 push 语义：max(4, 2*jlen)），不拷贝旧块——
         * 下面按 jlen 全量重写。 */
        int32_t newCap = jlen < 4 ? 4 : jlen * 2;
        void *nb = malloc((size_t)(uint32_t)newCap * 8);
        if (!nb) return;
        dataOff = (int32_t)(uintptr_t)nb;
        memcpy((void *)(uintptr_t)(aoff + 4), &newCap, 4);
        memcpy((void *)(uintptr_t)(aoff + 8), &dataOff, 4);
        cap = newCap;
    }
    memcpy((void *)(uintptr_t)aoff, &jlen, 4);
    for (int32_t i = 0; i < cap; i++) {
        int64_t el = (int64_t)0x7FF9000000000002ULL;   /* HOLE：洞/超出长度 */
        if (i < jlen) {
            JSAtom a = JS_NewAtomUInt32(ctx, (uint32_t)i);
            int has = (a != JS_ATOM_NULL) ? JS_HasProperty(ctx, arr, a) : 0;
            if (a != JS_ATOM_NULL) JS_FreeAtom(ctx, a);
            if (has > 0) {
                JSValue v = JS_GetPropertyUint32(ctx, arr, (uint32_t)i);
                el = qz_ret(ctx, v);
            }
        }
        memcpy((void *)(uintptr_t)((uint32_t)dataOff + i * 8), &el, 8);
    }
}

/* 从 QuickJS 数组构造 wasm 数组句柄（0x7FFB|blockOff）：块头 malloc，元素由
 * qz_arr_writeback 标签化写入。用于方法 rest 形参的动态打包（C 侧当调用点）。
 * 块头/数据块不 free（与字符串句柄同口径的泄漏接受）。 */
static int64_t qz_new_arr_from_js(JSContext *ctx, JSValue arr)
{
    (void)ctx;
    void *hdr = malloc(16);
    if (!hdr) return ((int64_t)0x7FF9 << 48);
    uint32_t aoff = (uint32_t)(uintptr_t)hdr;
    { int32_t z = 0; memcpy(hdr, &z, 4);
      memcpy((void *)(uintptr_t)(aoff + 4), &z, 4);
      memcpy((void *)(uintptr_t)(aoff + 8), &z, 4);
      memcpy((void *)(uintptr_t)(aoff + 12), &z, 4); }
    qz_arr_writeback(aoff, arr);
    return ((int64_t)0x7FFB << 48) | aoff;
}
static int64_t qz_args_array_from_js(JSContext *ctx, int argc, JSValueConst *argv)
{
    JSValue ra = JS_NewArray(ctx);
    for (int32_t i = 0; i < argc; i++)
        JS_SetPropertyUint32(ctx, ra, (uint32_t)i, JS_DupValue(ctx, argv[i]));
    int64_t h = qz_new_arr_from_js(ctx, ra);
    JS_FreeValue(ctx, ra);
    return h;
}

/* 块 → 既有 JS 数组：按块当前内容覆盖元素并把 length 改成 alen。
 * 与 qz_arr_writeback 反向配对。必须在数组**已存在**时也能重放（缓存命中走这条），
 * 故长度收缩要显式截掉尾部旧元素。 */
static void qz_arr_fill(JSContext *ctx, JSValue arr, int32_t alen, uint32_t dataOff)
{
    for (int32_t i = 0; i < alen; i++) {
        int64_t el = 0;
        memcpy(&el, (const void *)(uintptr_t)(dataOff + (uint32_t)i * 8u), 8);
        if (el == (int64_t)0x7FF9000000000002ULL) {
            /* HOLE（0x7FF9|2）→ 缺属性；显式 undefined（0x7FF9|0）仍是自有属性。
             * 之前只把 low=0 当洞，HOLE 落进 qz_tojs 句柄表 idx=2 的垃圾值 →
             * 洞变自有属性（Object.hasOwn/in 假 true，join 打印脏值）。 */
            JSAtom a = JS_NewAtomUInt32(ctx, (uint32_t)i);
            if (a != JS_ATOM_NULL) { JS_DeleteProperty(ctx, arr, a, 0); JS_FreeAtom(ctx, a); }
            continue;
        }
        JS_SetPropertyUint32(ctx, arr, (uint32_t)i, qz_tojs(ctx, el));
    }
    JSValue lv = JS_NewInt32(ctx, alen);
    JS_SetPropertyStr(ctx, arr, "length", lv);
}

static JSValue qz_tojs(JSContext *ctx, int64_t b)
{
    uint64_t bits = (uint64_t)b;
    uint64_t tag = bits >> 48;
    /* canonical quiet NaN = 0x7FF8000000000000，高 16 位恰为 0x7FF8（BigInt 句柄标记）。
     * 必须先排除，否则 NaN 会被当成句柄下标 0 → 静默读成 undefined。*/
    if (bits == 0x7FF8000000000000ULL) return JS_NAN;
    /* 其余非句柄位型（|tag| 不在句柄区间）按 f64 位型解释。*/
    if (tag < 0x7FF8 || tag > 0x7FFF) {
        double f;
        memcpy(&f, &b, 8);
        return JS_NewFloat64(ctx, f);
    }
    if (tag == 0x7FFA) {
        uint32_t off = (uint32_t)(b & 0xFFFFFFFF);
        const char *mem = (const char *)(uintptr_t)off;
        uint32_t len;
        memcpy(&len, mem, 4);
        return JS_NewStringLen(ctx, mem + 4, len);
    }
    if (tag == 0x7FFC) return JS_NewBool(ctx, (int)(b & 1));  /* 布尔句柄 */
    if (tag == 0x7FF9) {  /* handle table；idx 0=undefined / 1=null / 2=HOLE 固定槽（emitter 约定）*/
        uint32_t idx = (uint32_t)(b & 0xFFFFFFFF);
        if (idx == 0 || idx == 2) return JS_UNDEFINED;
        if (idx == 1) return JS_NULL;
        if (idx >= QZ_POJO_MIN_OFF) return qz_pojo_materialize(ctx, idx, 0);   /* in-module POJO（句柄表索引不可能这么大）*/
        if (idx < (uint32_t)g_handle_count) return JS_DupValue(ctx, g_handles[idx]);
    }
    if (tag == 0x7FF8) {  /* BigInt 句柄（BIG_HI|idx；idx≠0，0=canonical NaN） */
        uint32_t idx = (uint32_t)(b & 0xFFFFFFFF);
        if (idx != 0 && idx < (uint32_t)g_handle_count) return JS_DupValue(ctx, g_handles[idx]);
    }
    if (tag == 0x7FFB) { /* 数组：[len:i32][?:i32][dataOff:i32][elem:i64 × len]
                          * 元素是 tagged i64 → 递归转换。不转会让 method_call 的
                          * `join`/`indexOf` 等内建收到 undefined 而静默返回 +0。*/
        uint32_t aoff = (uint32_t)(b & 0xFFFFFFFF);
        int32_t alen = 0, dataOff = 0;
        memcpy(&alen, (const void *)(uintptr_t)aoff, 4);
        memcpy(&dataOff, (const void *)(uintptr_t)(aoff + 8), 4);
        if (alen < 0 || alen > 1000000) return JS_UNDEFINED;
        for (int i = 0; i < g_arr_cache_n; i++)        /* 同句柄 → 同一个 JS 数组（别名）*/
            if (g_arr_cache[i].off == aoff && !JS_IsUndefined(g_arr_cache[i].js)) {
                /* 命中也**必须按块重灌**：arena 块地址会被回收复用，同址缓存项可能是
                 * 另一个（更早的）数组的镜像 → 直接返回就是静默错值（实测：复用块读回
                 * 长度 0 的旧镜像，join 得 ""）。重灌既保住别名身份，又让内容跟上块。*/
                JSValue m = g_arr_cache[i].js;
                qz_arr_fill(ctx, m, alen, (uint32_t)dataOff);
                return JS_DupValue(ctx, m);
            }
        JSValue arr = JS_NewArray(ctx);
        if (dataOff) qz_arr_fill(ctx, arr, alen, (uint32_t)dataOff);
        if (g_arr_cache_n >= QZ_ARR_CACHE_MAX) {       /* 满：整体丢弃（缓存只是优化）*/
            for (int i = 0; i < g_arr_cache_n; i++) JS_FreeValue(ctx, g_arr_cache[i].js);
            g_arr_cache_n = 0;
        }
        g_arr_cache[g_arr_cache_n].off = aoff;
        g_arr_cache[g_arr_cache_n].js = JS_DupValue(ctx, arr);
        g_arr_cache_n++;
        return arr;
    }
    if (tag == 0x7FFD) { /* 宿主对象：句柄表直取 */ 
        uint32_t idx = (uint32_t)(b & 0xFFFFFFFF);
        if (idx < (uint32_t)g_handle_count) return JS_DupValue(ctx, g_handles[idx]);
        return JS_UNDEFINED;
    }
    /* 闭包值 → JS 函数（惰性 + 按 off 缓存，=== 身份保持）。宿主内建拿回调
     * （new Promise(executor)、then(cb)、Array.from(x, fn)…）时必须可调用；
     * qz_js_closure_cb 经 qz_lam_dispatch 回到 wasm，与数组回调同一条蹦床。
     * 缓存同一 off → 同一函数，避免 f === f 为 false。*/
    if (tag == 0x7FFF) return qz_closure_materialize(ctx, (uint32_t)(b & 0xFFFFFFFF));
    if (tag == 0x7FFE) { /* 类实例：同 POJO 布局（[0]=clsId [4]=size [f…]），同样物化 */
        uint32_t inst = (uint32_t)(b & 0xFFFFFFFF);
        return inst ? qz_pojo_materialize(ctx, inst, 1) : JS_NewObject(ctx);
    }
    return JS_UNDEFINED;  /* 其他 tag 后续 */
}

static int64_t qz_ret(JSContext *ctx, JSValue r)
{
    /* wasm32 走 JS_NAN_BOXING：JS_VALUE_GET_TAG 对 float64 返回位型高位（如 0x3FF00000），
     * 只有 JS_VALUE_GET_NORM_TAG 才归一为 JS_TAG_* 常量。用错会把数值误判成对象句柄。*/
    int tag = JS_VALUE_GET_NORM_TAG(r);
    if (tag == JS_TAG_INT || tag == JS_TAG_FLOAT64) {
        double f = 0.0;
        JS_ToFloat64(ctx, &f, r);
        int64_t bits;
        memcpy(&bits, &f, 8);
        return bits;
    }
    if (tag == JS_TAG_STRING) {
        size_t len;
        const char *utf8 = JS_ToCStringLen(ctx, &len, r);
        if (!utf8) return 0;
        char *buf = (char *)malloc(4 + len);
        if (!buf) { JS_FreeCString(ctx, utf8); return 0; }
        uint32_t off = (uint32_t)(uintptr_t)buf;
        memcpy(buf, &len, 4);
        memcpy(buf + 4, utf8, len);
        JS_FreeCString(ctx, utf8);
        return ((int64_t)0x7FFA << 48) | off;
    }
    if (tag == JS_TAG_BOOL) return ((int64_t)0x7FFC << 48) | (JS_VALUE_GET_BOOL(r) ? 1 : 0);
    /* 固定槽：undefined = 0x7FF9|0，null = 0x7FF9|1（emitter 约定，见 _emitUndefined/_emitNull）。*/
    if (JS_IsUndefined(r)) return ((int64_t)0x7FF9 << 48);
    if (JS_IsNull(r))      return ((int64_t)0x7FF9 << 48) | 1;
    /* 缓存对象/数组回到原内存句柄：保持嵌套对象别名（Object.assign 共享引用、
     * Map 存取同一数组）与身份比较（===）。 */
    if (JS_IsObject(r)) {
        void *rp = JS_VALUE_GET_PTR(r);
        if (JS_IsArray(r)) {
            for (int i = 0; i < g_arr_cache_n; i++)
                if (!JS_IsUndefined(g_arr_cache[i].js) && JS_VALUE_GET_PTR(g_arr_cache[i].js) == rp)
                    return ((int64_t)0x7FFB << 48) | g_arr_cache[i].off;
        }
        for (int i = 0; i < g_pojo_cache_n; i++)
            if (!JS_IsUndefined(g_pojo_cache[i].js) && JS_VALUE_GET_PTR(g_pojo_cache[i].js) == rp) {
                uint64_t tag = g_pojo_cache[i].is_inst ? 0x7FFEULL : 0x7FF9ULL;
                return (int64_t)((tag << 48) | g_pojo_cache[i].off);
            }
    }
    int idx = g_handle_count;
    if (idx >= QZ_MAX_HANDLES) { JS_FreeValue(ctx, r); return 0; }   /* 表满：释放 r（避免泄漏）+ 返回 undefined（0x7FF9|0），不递增计数 */
    g_handle_count = idx + 1;
    g_handles[idx] = JS_DupValue(ctx, r);
    if (JS_IsBigInt(r)) return ((int64_t)0x7FF8 << 48) | (uint32_t)idx;  /* BigInt 句柄（BIG_HI） */
    /* 对象/闭包/数组等 → handle table 注册（0x7FF9 | idx） */
    return ((int64_t)0x7FF9 << 48) | (uint32_t)idx;
}

/* C 原语设置可捕获异常（in-module 档 JS_Throw* 不可达产物的 __err）。取 err 所有权。 */
static void qz_set_throw(JSContext *ctx, JSValue err)
{
    if (g_throw_set) JS_FreeValue(ctx, g_throw_val);
    g_throw_val = err;   /* 取所有权（调用方传 fresh value，不 dup） */
    g_throw_set = 1;
}

__attribute__((export_name("wasm_threw")))
void qz_guest_wasm_threw(int64_t err)
{
    g_wasm_threw_val = err;
    g_wasm_threw_set = 1;
}

/* AOT QZ 契约版本：必须与 src/qzvm/aot/emit/consts.js 的 QZ_CONTRACT_VERSION 一致
 * （check_qz_signatures.mjs 校验）。产物导出的 __qz_contract 与此比对。 */
#define QZ_AOT_CONTRACT_VERSION 1
__attribute__((export_name("contract_version")))
int32_t qz_guest_contract_version(void)
{
    return QZ_AOT_CONTRACT_VERSION;
}

/* 在 JS 回调包装（QuickJS 调用）返回前把产物 throw 转成 QuickJS 异常。 */
static int qz_js_throw_pending_wasm(JSContext *ctx)
{
    if (!g_wasm_threw_set) return 0;
    int64_t h = g_wasm_threw_val;
    g_wasm_threw_set = 0;
    JSValue v = qz_tojs(ctx, h);
    JS_Throw(ctx, v);
    return 1;
}

/* emitter 的 qz.interp_fn_value：从 guest realm 的 __qzc_interp 取 JS 函数，
 * 转为 wasm 侧可经 call_value 调用的 tagged handle。 */
__attribute__((export_name("interp_fn_value")))
int64_t qz_guest_interp_fn_value(int32_t name_id)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    size_t len = 0;
    const char *name = qz_str_by_id(name_id, &len);
    if (!name) {
        qz_set_throw(ctx, JS_NewString(ctx, "interp_fn_value: invalid string id"));
        return 0;
    }
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue table = JS_GetPropertyStr(ctx, global, "__qzc_interp");
    JS_FreeValue(ctx, global);
    if (!JS_IsObject(table)) {
        JS_FreeValue(ctx, table);
        table = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, table, "name", JS_NewString(ctx, "ReferenceError"));
        JS_SetPropertyStr(ctx, table, "message",
            JS_NewString(ctx, "interp_fn_value: __qzc_interp is missing"));
        qz_set_throw(ctx, table);
        return 0;
    }
    JSAtom atom = JS_NewAtomLen(ctx, name, len);
    JSValue fn = JS_GetProperty(ctx, table, atom);
    JS_FreeAtom(ctx, atom);
    JS_FreeValue(ctx, table);
    if (JS_IsUndefined(fn)) {
        table = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, table, "name", JS_NewString(ctx, "ReferenceError"));
        JS_SetPropertyStr(ctx, table, "message",
            JS_NewString(ctx, "interp_fn_value: binding is missing"));
        qz_set_throw(ctx, table);
        return 0;
    }
    int64_t out = qz_ret(ctx, fn);
    JS_FreeValue(ctx, fn);
    return out;
}

/* emitter _emitErrCheck 调用：取出 pending throw（转 handle 写入产物 __err），取完清零。 */
__attribute__((export_name("take_err")))
int64_t qz_guest_take_err(void)
{
    if (g_wasm_threw_set) {
        g_wasm_threw_set = 0;
        return g_wasm_threw_val;
    }
    if (!g_throw_set) return 0;
    g_throw_set = 0;
    JSContext *ctx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
    if (!ctx) return 0;   /* 理论不可达；泄漏 g_throw_val 保命 */
    /* 手动入表（不经 qz_ret：其表满路径会 free 入参，与所有权转让冲突）。 */
    int idx = g_handle_count;
    if (idx >= QZ_MAX_HANDLES) { JS_FreeValue(ctx, g_throw_val); return ((int64_t)0x7FF9 << 48); }
    g_handle_count = idx + 1;
    g_handles[idx] = g_throw_val;   /* 转让所有权（不 dup） */
    return ((int64_t)0x7FF9 << 48) | (uint32_t)idx;
}

/* 未声明标识符读：查运行期全局（URL/console/process 等）。存在 → JS 值经 qz_ret 入句柄表；
 * 不存在 → ReferenceError 入 g_throw_val（emitter _emitErrCheck 经 take_err 转入 catch）。
 * 与宿主档 qzvm.ref_get 语义一致——此前两档均静默 undefined。 */
__attribute__((export_name("ref_get")))
int64_t qz_guest_ref_get(int32_t nameId)
{
    if (!g_current_rt) return ((int64_t)0x7FF9 << 48);
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return ((int64_t)0x7FF9 << 48);
    size_t nlen = 0;
    const char *s = qz_str_by_id(nameId, &nlen);
    if (!s || nlen >= 64) return ((int64_t)0x7FF9 << 48);
    char nm[64];
    memcpy(nm, s, nlen); nm[nlen] = '\0';
    JSValue g = JS_GetGlobalObject(ctx);
    JSAtom at = JS_NewAtom(ctx, nm);
    int has = JS_HasProperty(ctx, g, at);
    JSValue v = has > 0 ? JS_GetProperty(ctx, g, at) : JS_UNDEFINED;
    JS_FreeAtom(ctx, at);
    JS_FreeValue(ctx, g);
    if (has <= 0) {
        JS_ThrowReferenceError(ctx, "%s is not defined", nm);
        JSValue ex = JS_GetException(ctx);
        if (!JS_IsException(ex)) qz_set_throw(ctx, ex);
        else JS_FreeValue(ctx, ex);
        return ((int64_t)0x7FF9 << 48);
    }
    int64_t out = qz_ret(ctx, v);
    JS_FreeValue(ctx, v);
    return out;
}

/* 动态类值（class_expr_value 克隆的 clsId）判定：定义见 classMeta 节。
 * 命中返回 clsId；这些值支持**静态**成员（方法/访问器/字段）按 clsId 解析。
 * 未登记的 clsId 返回 -1（那是普通类值或实例，走各自原路径）。*/
static int32_t qz_dyncls_cls(uint32_t low);
static void qz_dyncls_loud(JSContext *ctx, const char *what);
static int32_t qz_clsmeta_static_chain(int32_t clsId, int32_t nameStrId, int32_t *n_out);
static int32_t qz_clsmeta_static_accessor_chain(int32_t clsId, int32_t nameStrId,
                                               int wantSet, int32_t *found);
static int32_t qz_clsmeta_static_field_chain(int32_t clsId, int32_t nameStrId);
static int64_t qz_static_chain_get(int32_t clsId, int32_t nameStrId, int32_t *hit);
/* qz_guest_static_set 是导出原语（static_set），前向声明不可加 static——否则内部链接
 * 吞掉 export_name，产物 import qz.static_set 时链接失败。定义见 statics 节。*/
void qz_guest_static_set(int32_t clsId, int32_t nameStrId, int64_t val);
/* 类值判定（tag 0x7FFE 且低 32 位是 clsId，静态或动态）→ clsId；实例/其它 -1。
 * 定义见 classMeta 节。删除/`in`/转字符串这类「接收者当对象」的原语要先分流，
 * 否则 qz_tojs 会把 clsId 当内存基址物化 → 读垃圾并静默返回错值。*/
static int32_t qz_clsvalue_of(int64_t v);
static void qz_clsval_loud(JSContext *ctx, const char *what);
/* 类值的属性删除 = 静态属性删除（定义见 statics 节）。*/
static void qz_static_delete(JSContext *ctx, int32_t clsId, int32_t nameStrId);
static int32_t qz_sym_meta_sid(JSContext *ctx, JSValue sym);
static int qz_desc_has(JSContext *ctx, JSValue obj, const char *prop);
static JSValue qz_desc_get(JSContext *ctx, JSValue obj, const char *prop);
static int qz_desc_syntax_ok(JSContext *ctx, JSValue desc);
static int qz_class_set_static_impl(JSContext *ctx, int32_t clsId, int32_t nameId, int64_t val, int throw_on_fail);
static int qz_class_delete_static_impl(JSContext *ctx, int32_t clsId, int32_t nameId, int throw_on_fail);
static int64_t qz_class_get_prop(JSContext *ctx, int32_t clsId, int32_t nameId, int64_t recv, int *found);
static int qz_class_has_prop(JSContext *ctx, int32_t clsId, JSValue key);
static JSValue qz_class_proto_obj(JSContext *ctx, int32_t clsId);
static int32_t qz_class_proto_cls_of_js(JSContext *ctx, JSValueConst v);
static JSValue qz_cls_inst_method_fn(JSContext *ctx, int32_t clsId, int32_t slot,
                                     int32_t n, int32_t rest, int kind);
static void qz_class_proto_reset(void);
static void qz_cls_inst_fn_reset(void);
static JSValue qz_meta_key_js(JSContext *ctx, int32_t sid);
typedef struct { int32_t sid; int is_sym; } qz_ckey_t;
static int qz_class_own_kind_at(int32_t clsId, int32_t sid);
static int qz_class_own_is_enum(int32_t clsId, int32_t sid);
static int qz_class_own_keys_list(int32_t clsId, qz_ckey_t *out, int cap);
static JSValue qz_class_key_to_js(JSContext *ctx, qz_ckey_t k);
static int32_t qz_class_key_sid(JSContext *ctx, int32_t clsId, JSValue key);
static int64_t qz_class_method_fn_handle(JSContext *ctx, int32_t ownerClsId, int32_t slot, int kind);
static void qz_class_assign_into(JSContext *ctx, int64_t dst, int32_t srcClsId);
static JSValue qz_class_own_values_array(JSContext *ctx, int32_t clsId, int entries);
static JSValue qz_class_gopds_obj(JSContext *ctx, int32_t clsId);
static JSValue qz_class_desc_for_key(JSContext *ctx, int32_t clsId, JSValue key, int *found);
/* 类值句柄构造（定义见 M6b 类元数据节）：实例 .constructor 要用。*/
int64_t qz_guest_class_value(int32_t clsId);

/* 把 JSValue 登记为**宿主对象**句柄（0x7FFD|idx）。与 qz_ret 的区别只在 tag：
 * emitter 对 0x7FFD 走 prop_get/prop_set（宿主属性），对 0x7FF9 走 POJO 内存
 * 内联快路径。普通函数 `new` 出来的实例是真正的 JS 对象，必须用前者，
 * 否则字段读按 POJO 偏移解析 → 垃圾值。*/
static int64_t qz_host_obj_handle(JSContext *ctx, JSValue r)
{
    int idx = g_handle_count;
    if (idx >= QZ_MAX_HANDLES) { JS_FreeValue(ctx, r); return 0; }
    g_handle_count = idx + 1;
    g_handles[idx] = r;                     /* 转移所有权 */
    return ((int64_t)0x7FFD << 48) | (uint32_t)idx;
}

/* ── M6b PoC: string_concat C（JS 字符串拼接，handle table 原语）────────── */
/* emitter 产物 import "qz" "string_concat" (i64,i64)->i64。
 * JS_ConcatString 非公开 API → 用 JS_ToCString + C memcpy 拼接 + JS_NewStringLen。
 * qz_tojs 解 a,b（字符串句柄 → JSValue），qz_ret 装回（JSValue → 0x7FFA|off）。
 * g_current_rt NULL 时 fallback 返回 a。 */
__attribute__((export_name("string_concat")))
int64_t qz_guest_string_concat(int64_t a, int64_t b)
{
    /* 宿主 qz.string_concat = JS a + b（含 ToPrimitive default / 字符串拼接分支）。 */
    return qz_guest_add(a, b);
}

/* 字符串关系比较：按 UTF-16 code unit 字典序（ECMA-262 IsLessThan）。 */
static int qz_js_str_cmp(JSContext *ctx, JSValue a, JSValue b)
{
    size_t la = 0, lb = 0;
    const uint16_t *sa = JS_ToCStringLenUTF16(ctx, &la, a);
    const uint16_t *sb = JS_ToCStringLenUTF16(ctx, &lb, b);
    int cmp = 0;
    if (sa && sb) {
        size_t n = la < lb ? la : lb;
        for (size_t i = 0; i < n; i++) {
            if (sa[i] != sb[i]) { cmp = sa[i] < sb[i] ? -1 : 1; break; }
        }
        if (cmp == 0) cmp = la < lb ? -1 : (la > lb ? 1 : 0);
    }
    if (sa) JS_FreeCStringUTF16(ctx, sa);
    if (sb) JS_FreeCStringUTF16(ctx, sb);
    return cmp;
}

/* ── M6b PoC: lt/gt/str_len 批量原语（比较+长度，验布尔 tag）────────── */
__attribute__((export_name("lt")))
int64_t qz_guest_lt(int64_t a, int64_t b)
{
    if (!g_current_rt) return a;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return a;
    JSValue va = qz_tojs(ctx, a), vb = qz_tojs(ctx, b);
    JSValue vr;
    if (JS_IsString(va) && JS_IsString(vb)) {
        vr = JS_NewBool(ctx, qz_js_str_cmp(ctx, va, vb) < 0);
    } else {
        double fa = 0, fb = 0;
        JS_ToFloat64(ctx, &fa, va);
        JS_ToFloat64(ctx, &fb, vb);
        vr = JS_NewBool(ctx, fa < fb);
    }
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, va); JS_FreeValue(ctx, vb); JS_FreeValue(ctx, vr);
    return r;
}

__attribute__((export_name("gt")))
int64_t qz_guest_gt(int64_t a, int64_t b)
{
    if (!g_current_rt) return a;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return a;
    JSValue va = qz_tojs(ctx, a), vb = qz_tojs(ctx, b);
    JSValue vr;
    if (JS_IsString(va) && JS_IsString(vb)) {
        vr = JS_NewBool(ctx, qz_js_str_cmp(ctx, va, vb) > 0);
    } else {
        double fa = 0, fb = 0;
        JS_ToFloat64(ctx, &fa, va);
        JS_ToFloat64(ctx, &fb, vb);
        vr = JS_NewBool(ctx, fa > fb);
    }
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, va); JS_FreeValue(ctx, vb); JS_FreeValue(ctx, vr);
    return r;
}

__attribute__((export_name("str_len")))
int64_t qz_guest_str_len(int64_t a)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    JSValue va = qz_tojs(ctx, a);
    /* JS 字符串 .length 是 UTF-16 码元数，不是 UTF-8 字节数（宿主档同口径）。 */
    JSValue lv = JS_GetPropertyStr(ctx, va, "length");
    double n = 0; JS_ToFloat64(ctx, &n, lv);
    JS_FreeValue(ctx, lv);
    JSValue vr = JS_NewFloat64(ctx, n);
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, va); JS_FreeValue(ctx, vr);
    return r;
}

/* ── M6b PoC: sub/mul/div/rem 算术原语（批量，qz_tojs/ret 模式）────────── */
__attribute__((export_name("sub")))
int64_t qz_guest_sub(int64_t a, int64_t b)
{
    if (!g_current_rt) return a;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return a;
    JSValue va = qz_tojs(ctx, a), vb = qz_tojs(ctx, b);
    double fa = 0, fb = 0;
    JS_ToFloat64(ctx, &fa, va);
    JS_ToFloat64(ctx, &fb, vb);
    JSValue vr = JS_NewFloat64(ctx, fa - fb);
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, va); JS_FreeValue(ctx, vb); JS_FreeValue(ctx, vr);
    return r;
}

__attribute__((export_name("mul")))
int64_t qz_guest_mul(int64_t a, int64_t b)
{
    if (!g_current_rt) return a;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return a;
    JSValue va = qz_tojs(ctx, a), vb = qz_tojs(ctx, b);
    double fa = 0, fb = 0;
    JS_ToFloat64(ctx, &fa, va);
    JS_ToFloat64(ctx, &fb, vb);
    JSValue vr = JS_NewFloat64(ctx, fa * fb);
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, va); JS_FreeValue(ctx, vb); JS_FreeValue(ctx, vr);
    return r;
}

__attribute__((export_name("div")))
int64_t qz_guest_div(int64_t a, int64_t b)
{
    if (!g_current_rt) return a;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return a;
    JSValue va = qz_tojs(ctx, a), vb = qz_tojs(ctx, b);
    double fa = 0, fb = 0;
    JS_ToFloat64(ctx, &fa, va);
    JS_ToFloat64(ctx, &fb, vb);
    JSValue vr = JS_NewFloat64(ctx, fa / fb);
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, va); JS_FreeValue(ctx, vb); JS_FreeValue(ctx, vr);
    return r;
}

__attribute__((export_name("rem")))
int64_t qz_guest_rem(int64_t a, int64_t b)
{
    if (!g_current_rt) return a;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return a;
    JSValue va = qz_tojs(ctx, a), vb = qz_tojs(ctx, b);
    double fa = 0, fb = 0;
    JS_ToFloat64(ctx, &fa, va);
    JS_ToFloat64(ctx, &fb, vb);
    JSValue vr = JS_NewFloat64(ctx, fmod(fa, fb));
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, va); JS_FreeValue(ctx, vb); JS_FreeValue(ctx, vr);
    return r;
}

/* ── M6b PoC: le/ge/seq/sne 比较原语（批量，布尔 tag）────────── */
__attribute__((export_name("le")))
int64_t qz_guest_le(int64_t a, int64_t b)
{
    if (!g_current_rt) return a;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return a;
    JSValue va = qz_tojs(ctx, a), vb = qz_tojs(ctx, b);
    JSValue vr;
    if (JS_IsString(va) && JS_IsString(vb)) {
        vr = JS_NewBool(ctx, qz_js_str_cmp(ctx, va, vb) <= 0);
    } else {
        double fa = 0, fb = 0;
        JS_ToFloat64(ctx, &fa, va);
        JS_ToFloat64(ctx, &fb, vb);
        vr = JS_NewBool(ctx, fa <= fb);
    }
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, va); JS_FreeValue(ctx, vb); JS_FreeValue(ctx, vr);
    return r;
}

__attribute__((export_name("ge")))
int64_t qz_guest_ge(int64_t a, int64_t b)
{
    if (!g_current_rt) return a;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return a;
    JSValue va = qz_tojs(ctx, a), vb = qz_tojs(ctx, b);
    JSValue vr;
    if (JS_IsString(va) && JS_IsString(vb)) {
        vr = JS_NewBool(ctx, qz_js_str_cmp(ctx, va, vb) >= 0);
    } else {
        double fa = 0, fb = 0;
        JS_ToFloat64(ctx, &fa, va);
        JS_ToFloat64(ctx, &fb, vb);
        vr = JS_NewBool(ctx, fa >= fb);
    }
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, va); JS_FreeValue(ctx, vb); JS_FreeValue(ctx, vr);
    return r;
}

/* 内存对象：POJO 0x7FF9(偏移>=QZ_POJO_MIN_OFF) 或类实例 0x7FFE(非类值)。 */
static int qz_is_mem_obj(int64_t v)
{
    uint16_t tag = (uint16_t)((uint64_t)v >> 48);
    uint32_t low = (uint32_t)((uint64_t)v & 0xFFFFFFFFu);
    if (tag == 0x7FF9 && low >= QZ_POJO_MIN_OFF) return 1;
    if (tag == 0x7FFE && low != 0 && qz_clsvalue_of(v) < 0) return 1;
    return 0;
}

/* 严格相等的共享实现（=== / !==）。JS 语义：
 *   类型不同 → false；数值 → 位型相等（NaN!==NaN；+0===-0）；
 *   字符串/对象/其他 → 同类型下按值或引用相等。
 * **不能** 用 JS_ToFloat64 比较：null 与 0 都变 0（null===0 会误判 true），
 * undefined 变 NaN（undefined===undefined 误判 false）。*/
static int qz_strict_eq(JSContext *ctx, int64_t a, int64_t b)
{
    /* 句柄 tag 区间 [0x7FF8, 0x7FFF]，但 0x7FF8|0（低位=0）是 canonical NaN
     * （数值，box(NaN)/f64Bits(NaN) 恰产此位型；见 emitter _emitIsBig 约定）。
     * BigInt 句柄 = 0x7FF8|低位≠0。NaN 须走数值分支（NaN!==NaN=false），
     * 否则两 NaN 会因 tag 相同+低位相等被误判为 true。*/
    uint64_t ua = (uint64_t)a, ub = (uint64_t)b;
    uint16_t ta = (uint16_t)(ua >> 48), tb = (uint16_t)(ub >> 48);
    int aHandle = (ta >= 0x7FF8 && ta <= 0x7FFF) && !(ta == 0x7FF8 && (uint32_t)ua == 0);
    int bHandle = (tb >= 0x7FF8 && tb <= 0x7FFF) && !(tb == 0x7FF8 && (uint32_t)ub == 0);
    if (!aHandle && !bHandle) {
        double fa, fb;
        memcpy(&fa, &a, 8); memcpy(&fb, &b, 8);
        if (fa != fa || fb != fb) return 0;      /* NaN !== NaN */
        return fa == fb;
    }
    /* 句柄表里的真实 JS 值（0x7FFD；0x7FF9 的 idx 2..QZ_POJO_MIN_OFF-1）：
     * 同一个值可能经 qz_ret(0x7FF9) 与 qz_host_obj_handle(0x7FFD) 拿到不同 tag/索引，
     * 必须先按底层 JS 值严格相等比较（不能先判 tag 不同）。0x7FF9 的 0/1 是
     * undefined/null，>= QZ_POJO_MIN_OFF 是内存块；内存块对象与表句柄（如
     * WeakRef(o).deref() 的 0x7FF9 句柄）也要物化后按 JS 引用比较，缓存保证同一
     * 内存对象得到同一 JS 对象（同 tag 两个内存对象仍可按偏移直比）。
     * 闭包 0x7FFF 不可物化，不在此列。 */
    int aTab = (ta == 0x7FFD) || (ta == 0x7FF9 && (uint32_t)ua >= 3 && (uint32_t)ua < QZ_POJO_MIN_OFF);
    int bTab = (tb == 0x7FFD) || (tb == 0x7FF9 && (uint32_t)ub >= 3 && (uint32_t)ub < QZ_POJO_MIN_OFF);
    int aMem = qz_is_mem_obj(a), bMem = qz_is_mem_obj(b);
    if ((aTab && bTab) || (aTab && bMem) || (bTab && aMem) || (aMem && bMem && ta != tb)) {
        JSValue va = qz_tojs(ctx, a), vb = qz_tojs(ctx, b);
        int same = JS_IsStrictEqual(ctx, va, vb);
        JS_FreeValue(ctx, va); JS_FreeValue(ctx, vb);
        return same;
    }
    /* 句柄：tag 不同必不相等（数值 vs 对象/串/null/undefined/布尔/实例） */
    if (ta != tb) return 0;
    /* 字符串（0x7FFA）：按内容比较——运行期拼接的字符串与 data 段字面量
     * 内容相同但偏移不同（bump 分配），比偏移会误判 false（宿主档走值比较）。 */
    if (ta == 0x7FFA) {
        uint32_t la = 0, lb = 0;
        memcpy(&la, (const void *)(uintptr_t)(uint32_t)ua, 4);
        memcpy(&lb, (const void *)(uintptr_t)(uint32_t)ub, 4);
        if (la != lb) return 0;
        return memcmp((const void *)(uintptr_t)((uint32_t)ua + 4),
                      (const void *)(uintptr_t)((uint32_t)ub + 4), la) == 0;
    }
    /* 其余句柄：引用相等即偏移相等（对象/数组/闭包/实例）；
     * null/undefined/布尔按低位。 */
    return (uint32_t)(ua & 0xFFFFFFFFu) == (uint32_t)(ub & 0xFFFFFFFFu);
}

__attribute__((export_name("seq")))
int64_t qz_guest_seq(int64_t a, int64_t b)
{
    int eq;
    if (!g_current_rt) { eq = (a == b); }
    else {
        JSContext *ctx = qz_get_active_jsctx(g_current_rt);
        eq = ctx ? qz_strict_eq(ctx, a, b) : (a == b);
    }
    return (int64_t)(((uint64_t)0x7FFC << 48) | (eq ? 1u : 0u));
}

__attribute__((export_name("sne")))
int64_t qz_guest_sne(int64_t a, int64_t b)
{
    int eq;
    if (!g_current_rt) { eq = (a == b); }
    else {
        JSContext *ctx = qz_get_active_jsctx(g_current_rt);
        eq = ctx ? qz_strict_eq(ctx, a, b) : (a == b);
    }
    return (int64_t)(((uint64_t)0x7FFC << 48) | (eq ? 0u : 1u));
}

/* ── M6b PoC: neg/bnot/band/bor/bxor/truthy 原语（一元+位+布尔）────────── */
/* JS ToInt32（ECMA-262 7.1.9）：截断后对 2^32 取模并环绕到 int32；NaN/±Inf → 0。
 * C 的 (int32_t)double 对越界值是 UB/饱和，不能直接当 ToInt32 用。*/
static int32_t qz_bit_i32(double x)
{
    if (!isfinite(x)) return 0;
    double m = fmod(trunc(x), 4294967296.0);
    if (m < 0) m += 4294967296.0;
    return (int32_t)(uint32_t)m;
}
__attribute__((export_name("neg")))
int64_t qz_guest_neg(int64_t a)
{
    if (!g_current_rt) return a;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return a;
    JSValue va = qz_tojs(ctx, a);
    double fa = 0;
    JS_ToFloat64(ctx, &fa, va);
    JSValue vr = JS_NewFloat64(ctx, -fa);
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, va); JS_FreeValue(ctx, vr);
    return r;
}

__attribute__((export_name("bnot")))
int64_t qz_guest_bnot(int64_t a)
{
    if (!g_current_rt) return a;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return a;
    JSValue va = qz_tojs(ctx, a);
    double fa = 0;
    JS_ToFloat64(ctx, &fa, va);
    JSValue vr = JS_NewFloat64(ctx, (double)(int32_t)(~(uint32_t)qz_bit_i32(fa)));
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, va); JS_FreeValue(ctx, vr);
    return r;
}

/* BigInt 句柄判定：0x7FF8|低32≠0（低32=0 是 canonical NaN）。 */
static int qz_tag_is_bigint(int64_t v)
{
    uint64_t u = (uint64_t)v;
    return (uint16_t)(u >> 48) == 0x7FF8 && (uint32_t)u != 0;
}

__attribute__((export_name("band")))
int64_t qz_guest_band(int64_t a, int64_t b)
{
    if (!g_current_rt) return a;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return a;
    if (qz_tag_is_bigint(a) || qz_tag_is_bigint(b)) {
        qz_set_throw(ctx, JS_NewTypeError(ctx, "cannot mix BigInt and other types, use explicit conversions"));
        return 0;
    }
    JSValue va = qz_tojs(ctx, a), vb = qz_tojs(ctx, b);
    double fa = 0, fb = 0;
    JS_ToFloat64(ctx, &fa, va);
    JS_ToFloat64(ctx, &fb, vb);
    JSValue vr = JS_NewFloat64(ctx, (double)(qz_bit_i32(fa) & qz_bit_i32(fb)));
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, va); JS_FreeValue(ctx, vb); JS_FreeValue(ctx, vr);
    return r;
}

__attribute__((export_name("bor")))
int64_t qz_guest_bor(int64_t a, int64_t b)
{
    if (!g_current_rt) return a;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return a;
    if (qz_tag_is_bigint(a) || qz_tag_is_bigint(b)) {
        qz_set_throw(ctx, JS_NewTypeError(ctx, "cannot mix BigInt and other types, use explicit conversions"));
        return 0;
    }
    JSValue va = qz_tojs(ctx, a), vb = qz_tojs(ctx, b);
    double fa = 0, fb = 0;
    JS_ToFloat64(ctx, &fa, va);
    JS_ToFloat64(ctx, &fb, vb);
    JSValue vr = JS_NewFloat64(ctx, (double)(qz_bit_i32(fa) | qz_bit_i32(fb)));
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, va); JS_FreeValue(ctx, vb); JS_FreeValue(ctx, vr);
    return r;
}

__attribute__((export_name("bxor")))
int64_t qz_guest_bxor(int64_t a, int64_t b)
{
    if (!g_current_rt) return a;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return a;
    if (qz_tag_is_bigint(a) || qz_tag_is_bigint(b)) {
        qz_set_throw(ctx, JS_NewTypeError(ctx, "cannot mix BigInt and other types, use explicit conversions"));
        return 0;
    }
    JSValue va = qz_tojs(ctx, a), vb = qz_tojs(ctx, b);
    double fa = 0, fb = 0;
    JS_ToFloat64(ctx, &fa, va);
    JS_ToFloat64(ctx, &fb, vb);
    JSValue vr = JS_NewFloat64(ctx, (double)(qz_bit_i32(fa) ^ qz_bit_i32(fb)));
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, va); JS_FreeValue(ctx, vb); JS_FreeValue(ctx, vr);
    return r;
}

/* ── M6b: 位移/幂/比较/类型判定原语 ────────────────────────────────
 * 共用「解包 → JS 运算 → 装箱」形态；与 band/bor 等既有原语一致。*/
#define QZ_BINOP(export_name_, cexpr_)                                        \
    __attribute__((export_name(#export_name_)))                               \
    int64_t qz_guest_##export_name_(int64_t a, int64_t b)                     \
    {                                                                         \
        if (!g_current_rt) return a;                                          \
        JSContext *ctx = qz_get_active_jsctx(g_current_rt);                   \
        if (!ctx) return a;                                                   \
        if (qz_tag_is_bigint(a) || qz_tag_is_bigint(b)) {                     \
            qz_set_throw(ctx, JS_NewTypeError(ctx, "BigInt operand has no 32-bit bitwise semantic")); \
            return 0;                                                         \
        }                                                                     \
        JSValue va = qz_tojs(ctx, a), vb = qz_tojs(ctx, b);                   \
        double fa = 0, fb = 0;                                                \
        JS_ToFloat64(ctx, &fa, va);                                           \
        JS_ToFloat64(ctx, &fb, vb);                                           \
        int32_t ia = qz_bit_i32(fa), ib = qz_bit_i32(fb);                     \
        JSValue vr = JS_NewFloat64(ctx, (cexpr_));                            \
        int64_t r = qz_ret(ctx, vr);                                          \
        JS_FreeValue(ctx, va); JS_FreeValue(ctx, vb); JS_FreeValue(ctx, vr);  \
        return r;                                                             \
    }

/* JS 位移按 32 位：操作数先 ToInt32；shl/shr 结果为 signed int32，
 * ushr 结果为 unsigned 32-bit 数值（-1 >>> 0 === 4294967295）。*/
QZ_BINOP(shl,  ((double)(int32_t)((uint32_t)ia << ((uint32_t)ib & 31))))
QZ_BINOP(shr,  ((double)(ia >> ((uint32_t)ib & 31))))
QZ_BINOP(ushr, ((double)((uint32_t)ia >> ((uint32_t)ib & 31))))

__attribute__((export_name("pow")))
int64_t qz_guest_pow(int64_t a, int64_t b)
{
    if (!g_current_rt) return a;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return a;
    JSValue va = qz_tojs(ctx, a), vb = qz_tojs(ctx, b);
    double fa = 0, fb = 0;
    JS_ToFloat64(ctx, &fa, va);
    JS_ToFloat64(ctx, &fb, vb);
    JSValue vr = JS_NewFloat64(ctx, pow(fa, fb));   /* math.h pow：与 JS ** 语义一致 */
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, va); JS_FreeValue(ctx, vb); JS_FreeValue(ctx, vr);
    return r;
}

/* math_pow(f64,f64)→f64：编译期常量折叠与裸 f64 路径用（无需装箱）。*/
__attribute__((export_name("math_pow")))
double qz_guest_math_pow(double a, double b) { return pow(a, b); }

__attribute__((export_name("math_rem")))
double qz_guest_math_rem(double a, double b) { return fmod(a, b); }   /* JS % 是 fmod 语义 */

/* to_i32(f64)→i32：JS ToInt32（ECMA-262 7.1.9）：先截断，再对 2^32 取模环绕，
 * NaN/±Inf → 0。num 档位运算的两个操作数都要这一步；wasm 的 i32.trunc_f64_s 越界即 trap。*/
__attribute__((export_name("to_i32")))
int32_t qz_guest_to_i32(double x)
{
    return qz_bit_i32(x);
}

/* to_num(v)→i64：ToNumber。字符串→数值，其余按 JS 语义。NaN 结果即 NaN 位型。*/
__attribute__((export_name("to_num")))
int64_t qz_guest_to_num(int64_t a)
{
    if (!g_current_rt) return a;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return a;
    JSValue va = qz_tojs(ctx, a);
    double f = 0;
    JS_ToFloat64(ctx, &f, va);
    JSValue vr = JS_NewFloat64(ctx, f);
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, va); JS_FreeValue(ctx, vr);
    return r;
}

/* is_nullish(v)→i32：v == null（undefined 0x7FF9|0 或 null 0x7FF9|1 固定槽）。*/
__attribute__((export_name("is_nullish")))
int32_t qz_guest_is_nullish(int64_t a)
{
    uint64_t bits = (uint64_t)a;
    return ((bits >> 48) == 0x7FF9 && (bits & 0xFFFFFFFF) <= 1) ? 1 : 0;
}

/* is_undef(v)→i32：v === undefined（固定槽 0x7FF9|0）。*/
__attribute__((export_name("is_undef")))
int32_t qz_guest_is_undef(int64_t a)
{
    return ((uint64_t)a == ((uint64_t)0x7FF9 << 48)) ? 1 : 0;
}

/* 比较类：直接落 JS_IsEqual，避免自行判型掩盖 NaN/跨类型语义。*/
__attribute__((export_name("eq")))
int64_t qz_guest_eq(int64_t a, int64_t b)
{
    if (!g_current_rt) return a;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return a;
    JSValue va = qz_tojs(ctx, a), vb = qz_tojs(ctx, b);
    JSValue vr = JS_NewBool(ctx, JS_IsEqual(ctx, va, vb));   /* == */
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, va); JS_FreeValue(ctx, vb); JS_FreeValue(ctx, vr);
    return r;
}

__attribute__((export_name("ne")))
int64_t qz_guest_ne(int64_t a, int64_t b)
{
    if (!g_current_rt) return a;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return a;
    JSValue va = qz_tojs(ctx, a), vb = qz_tojs(ctx, b);
    JSValue vr = JS_NewBool(ctx, !JS_IsEqual(ctx, va, vb));  /* != */
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, va); JS_FreeValue(ctx, vb); JS_FreeValue(ctx, vr);
    return r;
}

/* is_object(v)→i32：IsObject（对象/函数 true；null/原始值 false）。*/
__attribute__((export_name("is_object")))
int32_t qz_guest_is_object(int64_t a)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    JSValue v = qz_tojs(ctx, a);
    int r = (JS_IsObject(v) || JS_IsFunction(ctx, v)) ? 1 : 0;
    JS_FreeValue(ctx, v);
    return r;
}

/* in_op(k, o)→tagged bool：k in o（含原型链）。*/
__attribute__((export_name("in_op")))
int64_t qz_guest_in_op(int64_t key, int64_t obj)
{
    if (!g_current_rt) return (int64_t)((uint64_t)0x7FFC << 48);
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return (int64_t)((uint64_t)0x7FFC << 48);
    {
        int32_t clsVal = qz_clsvalue_of(obj);
        if (clsVal >= 0) {
            JSValue kc = qz_tojs(ctx, key);
            int found = qz_class_has_prop(ctx, clsVal, kc);
            JS_FreeValue(ctx, kc);
            return (int64_t)(((uint64_t)0x7FFC << 48) | (found ? 1u : 0u));
        }
    }
    /* 箭头闭包无 prototype：cell [off+16] = arrow 标志 → "prototype" in arrow 为 false（对齐 V8）。 */
    if ((uint16_t)((uint64_t)obj >> 48) == 0x7FFF) {
        int32_t arrow = 0;
        memcpy(&arrow, (const unsigned char *)(uintptr_t)((uint32_t)(uint64_t)obj + 16), 4);
        if (arrow & 1) {
            JSValue k2 = qz_tojs(ctx, key);
            const char *ks2 = JS_ToCString(ctx, k2);
            if (ks2 && strcmp(ks2, "prototype") == 0) { JS_FreeCString(ctx, ks2); JS_FreeValue(ctx, k2); return (int64_t)((uint64_t)0x7FFC << 48); }
            if (ks2) JS_FreeCString(ctx, ks2);
            JS_FreeValue(ctx, k2);
        }
    }
    if ((uint16_t)((uint64_t)obj >> 48) == 0x7FFE && qz_clsvalue_of(obj) < 0) {   // Error 子类继承 name/message（Error.prototype）
        int32_t cid0 = 0; memcpy(&cid0, (const void *)(uintptr_t)((uint32_t)((uint64_t)obj & 0xFFFFFFFFu)), 4);
        if (qz_clsmeta_err_builtin(cid0)) {
            JSValue kk0 = qz_tojs(ctx, key);
            size_t k0len = 0; const char *k0s = JS_ToCStringLen(ctx, &k0len, kk0);
            int hit = k0s && ((k0len == 4 && !memcmp(k0s, "name", 4)) || (k0len == 7 && !memcmp(k0s, "message", 7)));
            if (!hit && k0s && k0len == 5 && !memcmp(k0s, "stack", 5)) {
                uint32_t off0 = (uint32_t)((uint64_t)obj & 0xFFFFFFFFu);
                qz_mem_state_t st0;
                int own = qz_mem_state(ctx, obj, off0, "stack", 5, &st0);
                JS_FreeCString(ctx, k0s); JS_FreeValue(ctx, kk0);
                return (int64_t)(((uint64_t)0x7FFC << 48) | (uint32_t)(own ? 1u : 0u));
            }
            JS_FreeCString(ctx, k0s); JS_FreeValue(ctx, kk0);
            if (hit) return (int64_t)(((uint64_t)0x7FFC << 48) | 1u);
        }
    }
    JSValue k = qz_tojs(ctx, key), o = qz_tojs(ctx, obj);
    int found = 0;
    if (JS_IsObject(o)) {
        JSAtom atom = JS_ValueToAtom(ctx, k);
        if (atom != JS_ATOM_NULL) { found = JS_HasProperty(ctx, o, atom); JS_FreeAtom(ctx, atom); }
        else JS_FreeValue(ctx, JS_GetException(ctx));
    } else {
        /* 原始值右操作数：V8 抛 TypeError（宿主引擎文案不同 → 用 V8 措辞）。 */
        JSValue ks2 = JS_ToString(ctx, k), os2 = JS_ToString(ctx, o);
        const char *kc = JS_ToCString(ctx, ks2), *oc = JS_ToCString(ctx, os2);
        JS_ThrowTypeError(ctx, "Cannot use 'in' operator to search for '%s' in %s", kc ? kc : "", oc ? oc : "");
        if (kc) JS_FreeCString(ctx, kc);
        if (oc) JS_FreeCString(ctx, oc);
        JS_FreeValue(ctx, ks2); JS_FreeValue(ctx, os2);
        JSValue ex = JS_GetException(ctx);
        if (!JS_IsException(ex)) qz_set_throw(ctx, ex); else JS_FreeValue(ctx, ex);
        JS_FreeValue(ctx, k); JS_FreeValue(ctx, o);
        return (int64_t)((uint64_t)0x7FF9 << 48);
    }
    JSValue vr = JS_NewBool(ctx, found);
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, k); JS_FreeValue(ctx, o); JS_FreeValue(ctx, vr);
    return r;
}

/* typeof_host(v)→i32：宿主值是否为 JS 函数（typeof v === "function"）。*/
__attribute__((export_name("typeof_host")))
int32_t qz_guest_typeof_host(int64_t a)
{
    if (qz_clsvalue_of(a) >= 0) return 1;
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    JSValue va = qz_tojs(ctx, a);
    int32_t r = JS_IsFunction(ctx, va) ? 1 : 0;
    JS_FreeValue(ctx, va);
    return r;
}

__attribute__((export_name("truthy")))
int32_t qz_guest_truthy(int64_t a)
{
    /* 类实例（0x7FFE）是对象 → 恒真。必须先判：qz_tojs 不认识该 tag，
     * 会退到 undefined → 实例被误判 falsy（`if (inst)` 走错分支）。*/
    if ((uint16_t)((uint64_t)a >> 48) == 0x7FFE) return 1;
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    JSValue va = qz_tojs(ctx, a);
    int32_t r = JS_ToBool(ctx, va);
    JS_FreeValue(ctx, va);
    return r;
}

/* ── M6b: strId 字符串表（emitter i32 字段名 id → UTF-8）────────────────
 * emitter 的 i32 实参是模块字符串表下标（emitter.strings[]，宿主侧 JS 数组）。
 * in-module 下无 JS 数组，故宿主在调用 __set_strs 前把整张表序列化进共享
 * memory，guest 侧只读解析。格式（由宿主 qzvm.js 写入）：
 *   [count:i32] 紧接 count 个 [off:i32][len:i32]（相对 STRTAB_ENTRIES），
 *   每个 off 指向 [bytes...]（无 NUL）。
 * 地址约定：宿主按 emit 时的 __strtab_base 全局写入；未设置时退化为直读 0
 * （即把 id 当偏移，供手写 wasm/wat 用例）。*/
#define QZ_DYNSTR_BASE 1000000000
#define QZ_DYNSTR_CAP 512
static struct { char *s; int32_t len; } g_dynstr[QZ_DYNSTR_CAP];
static int32_t g_dynstr_n = 0;
static void qz_dynstr_reset(void)
{
    for (int32_t i = 0; i < g_dynstr_n; i++) { free(g_dynstr[i].s); g_dynstr[i].s = NULL; }
    g_dynstr_n = 0;
}
static const char *qz_str_by_id(int32_t id, size_t *out_len)
{
    if (id >= QZ_DYNSTR_BASE) {
        int32_t i = id - QZ_DYNSTR_BASE;
        if (i < 0 || i >= g_dynstr_n) return NULL;
        if (out_len) *out_len = (size_t)g_dynstr[i].len;
        return g_dynstr[i].s;
    }
    extern uint32_t qz_strtab_base_addr(void);
    uint32_t base = qz_strtab_base_addr();
    if (!base) return NULL;
    const unsigned char *p = (const unsigned char *)(uintptr_t)base;
    int32_t count;
    memcpy(&count, p, 4);
    if (id < 0 || id >= count) return NULL;
    int32_t off, len;
    memcpy(&off, p + 4 + id * 8, 4);
    memcpy(&len, p + 8 + id * 8, 4);
    if (out_len) *out_len = (size_t)len;
    return (const char *)(uintptr_t)off;
}

/* 反查：UTF-8 名字 → strId（-1 = 表里没有）。线性扫；`in` 运算符需要按名字
 * 查 classMeta（静态链），而调用点只有 JS 字符串值，没有 strId。*/
static int32_t qz_str_id_of(const char *s, size_t len)
{
    extern uint32_t qz_strtab_base_addr(void);
    uint32_t base = qz_strtab_base_addr();
    if (!base || !s) return -1;
    const unsigned char *p = (const unsigned char *)(uintptr_t)base;
    int32_t count;
    memcpy(&count, p, 4);
    for (int32_t i = 0; i < count; i++) {
        int32_t off, l;
        memcpy(&off, p + 4 + i * 8, 4);
        memcpy(&l, p + 8 + i * 8, 4);
        if (l == (int32_t)len && (len == 0 || memcmp((const void *)(uintptr_t)off, s, len) == 0)) return i;
    }
    for (int32_t i = 0; i < g_dynstr_n; i++)
        if (g_dynstr[i].len == (int32_t)len && (len == 0 || memcmp(g_dynstr[i].s, s, len) == 0))
            return QZ_DYNSTR_BASE + i;
    if (g_dynstr_n < QZ_DYNSTR_CAP) {
        char *cp = (char *)malloc(len + 1);
        if (cp) {
            if (len) memcpy(cp, s, len);
            cp[len] = '\0';
            g_dynstr[g_dynstr_n].s = cp;
            g_dynstr[g_dynstr_n].len = (int32_t)len;
            return QZ_DYNSTR_BASE + g_dynstr_n++;
        }
    }
    return -1;
}

/* qz_guest_str_id → JSValue：id → 共享内存 UTF-8 → 引擎字符串；无表时按偏移直读。*/
static JSValue qz_strval(JSContext *ctx, int32_t id)
{
    size_t len = 0;
    const char *s = qz_str_by_id(id, &len);
    if (!s) {                       /* 回退：id 视为 [len:i32][utf8] 偏移（手写用例） */
        const unsigned char *p = (const unsigned char *)(uintptr_t)(uint32_t)id;
        uint32_t l;
        memcpy(&l, p, 4);
        return JS_NewStringLen(ctx, (const char *)(p + 4), l);
    }
    return JS_NewStringLen(ctx, s, len);
}

/* ── M6b PoC: object_get/object_set（复杂原语，handle table + JS API）────── */
__attribute__((export_name("object_get")))
int64_t qz_guest_object_get(int64_t obj, int32_t keyId)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    JSValue o = qz_tojs(ctx, obj);
    JSValue k = qz_strval(ctx, keyId);
    size_t klen = 0;
    const char *kstr = JS_ToCStringLen(ctx, &klen, k);
    JSValue vr = kstr ? JS_GetPropertyStr(ctx, o, kstr) : JS_UNDEFINED;
    JS_FreeCString(ctx, kstr);
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, o); JS_FreeValue(ctx, k); JS_FreeValue(ctx, vr);
    return r;
}

__attribute__((export_name("object_set")))
void qz_guest_object_set(int64_t obj, int32_t keyId, int64_t val)
{
    if (!g_current_rt) return;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    JSValue o = qz_tojs(ctx, obj);
    JSValue k = qz_strval(ctx, keyId);
    JSValue v = qz_tojs(ctx, val);
    size_t klen = 0;
    const char *kstr = JS_ToCStringLen(ctx, &klen, k);
    /* JS_SetPropertyStr 接管 v 的所有权（成功/失败均消费）；不可再 JS_FreeValue(v)。*/
    if (kstr) { JS_SetPropertyStr(ctx, o, kstr, v); JS_FreeCString(ctx, kstr); }
    else      { JS_FreeValue(ctx, v); }
    JS_FreeValue(ctx, o); JS_FreeValue(ctx, k);
}

/* ── M6b: 属性写/删、下标访问、长度、对象合并、键序登记 ──────────────
 * 键有两种来源：i32 strId（编译期字符串表）与 i64 字符串句柄（运行期字符串）。
 * 键序/显式属性登记（field_order 系列）落对象自身的私有 Symbol 隐藏数组：
 * 承载插入序与「显式 undefined 自有属性」存在性，JS 反射不可见。*/

/* 取属性（缺失即 undefined，不抛异常）。*/
static JSValue qz_get_prop_key(JSContext *ctx, JSValue obj, JSValue key)
{
    /* 原始值按 JS 语义装箱后再读属性：字符串下标/长度、数字方法等。
     * Symbol 键走 JS_ValueToAtom（JS_GetProperty 同时接受 string/symbol atom）。*/
    JSValue target = obj;
    int boxed = 0;
    if (!JS_IsObject(obj)) {
        if (JS_IsNull(obj) || JS_IsUndefined(obj)) return JS_UNDEFINED;
        target = JS_ToObject(ctx, obj);
        if (JS_IsException(target)) { JS_FreeValue(ctx, JS_GetException(ctx)); return JS_UNDEFINED; }
        boxed = 1;
    }
    JSValue v = JS_UNDEFINED;
    JSAtom atom = JS_ValueToAtom(ctx, key);
    if (atom != JS_ATOM_NULL) {
        v = JS_GetProperty(ctx, target, atom);
        JS_FreeAtom(ctx, atom);
    } else JS_FreeValue(ctx, JS_GetException(ctx));
    if (boxed) JS_FreeValue(ctx, target);
    return v;
}

/* 设属性（失败静默，同非严格模式赋值）。val 所有权被接管。*/
static void qz_set_prop_key(JSContext *ctx, JSValue obj, JSValue key, JSValue val)
{
    if (!JS_IsObject(obj)) {   /* strict 赋值给原始值 → TypeError（字符串索引/属性只读）*/
        JS_FreeValue(ctx, val);
        JS_ThrowTypeError(ctx, "Cannot set property on %s",
                          JS_IsNull(obj) ? "null" : JS_IsUndefined(obj) ? "undefined" : "primitive");
        JSValue ex = JS_GetException(ctx);
        if (!JS_IsException(ex)) qz_set_throw(ctx, ex); else JS_FreeValue(ctx, ex);
        return;
    }
    JSAtom atom = JS_ValueToAtom(ctx, key);
    if (atom == JS_ATOM_NULL) { JS_FreeValue(ctx, JS_GetException(ctx)); JS_FreeValue(ctx, val); return; }
    int rc = JS_SetProperty(ctx, obj, atom, val);   /* 接管 val */
    JS_FreeAtom(ctx, atom);
    if (rc < 0) { JSValue ex = JS_GetException(ctx); if (!JS_IsException(ex)) qz_set_throw(ctx, ex); else JS_FreeValue(ctx, ex); }
}

/* ── 全局字段表：字段名 → 全局槽索引 ─────────────────────────────────────
 * emitter 的 fieldMap 是**全局**的（`_fieldIndex(name) = (idx+1)*8`），所有类的
 * 实例共用同一套偏移。故 C 侧只需一张有序名字表即可定位任意实例的字段，
 * 不必按类存布局。宿主经 __set_fields 注入：[count:i32][strOff:i32][len:i32]×count。*/
static uint32_t g_fields_base = 0;

__attribute__((export_name("__set_fields")))
void qz_guest_set_fields(int32_t base)
{
    /* 新模块换字段表：各模块 bump 从同一 INMOD_STR_BUMP 起，偏移会复用；旧缓存 JS 对象
     * 的身份/私有键序名单属于上一模块，必须清掉，否则新模块物化会沿用旧键序。 */
    if (g_current_rt && g_fields_base != (uint32_t)base) {
        JSContext *ctx = qz_get_active_jsctx(g_current_rt);
        if (ctx) { qz_pojo_cache_clear(ctx); qz_symprop_clear(ctx); }
        qz_pmeta_clear();
    }
    g_fields_base = (uint32_t)base;
}

/* 按属性名（字节）查全局字段索引；-1 = 该名不是字段。*/
static int32_t qz_field_index_named(const char *want, size_t wlen)
{
    if (!g_fields_base || wlen >= 256) return -1;
    const unsigned char *b = (const unsigned char *)(uintptr_t)g_fields_base;
    int32_t count;
    memcpy(&count, b, 4);
    for (int32_t i = 0; i < count; i++) {
        uint32_t off, len;
        memcpy(&off, b + 4 + i * 8, 4);
        memcpy(&len, b + 8 + i * 8, 4);
        if (len == wlen && memcmp((const void *)(uintptr_t)off, want, len) == 0) return i;
    }
    return -1;
}

/* 按 nameStrId 查全局字段索引；-1 = 该名不是字段。*/
static int32_t qz_field_index(int32_t nameStrId)
{
    size_t wlen = 0;
    const char *want = qz_str_by_id(nameStrId, &wlen);
    return want ? qz_field_index_named(want, wlen) : -1;
}

/* 内存块接收者（对象字面量 POJO / 类实例）：0x7FF9|off（off ≥ 块下界）或
 * 0x7FFE|off（实例；同 tag 的类值已被 qz_clsvalue_of 排除）。*/
static int qz_mem_block_of(int64_t v, uint32_t *off)
{
    uint16_t tag = (uint16_t)((uint64_t)v >> 48);
    uint32_t low = (uint32_t)((uint64_t)v & 0xFFFFFFFFu);
    if (tag == 0x7FF9) { if (low < QZ_POJO_MIN_OFF) return 0; *off = low; return 1; }
    if (tag == 0x7FFE) { if (qz_clsvalue_of(v) >= 0) return 0; *off = low; return 1; }
    return 0;
}

static int64_t qz_extra_set(uint32_t off, const char *name, size_t nlen, int64_t val)
{
    qz_pmeta_t *m = qz_pmeta_upsert(off, name, nlen);
    if (!m) return val;
    m->has_extra = 1;
    m->val = val;
    return val;
}

/* 写入前检查：不可写 pmeta 属性、冻结/密封/不可扩展块。返回 1 表示已抛错。 */
static int qz_mem_check_write(JSContext *ctx, int64_t target, uint32_t off, const char *name, size_t nlen)
{
    int flags = qz_pojo_flags(off);
    qz_pmeta_t *pm = qz_pmeta_find(off, name, nlen);
    int maybe_ro = pm && !pm->is_acc && !pm->writable;
    if (!flags && !maybe_ro) return 0;
    qz_mem_state_t st;
    qz_mem_state(ctx, target, off, name, nlen, &st);
    if (st.exists) {
        if (st.is_acc) return 0;
        if (!st.writable) {
            qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot assign to read only property '%s'", name));
            return 1;
        }
    } else if (flags & (QZ_POJO_FROZEN | QZ_POJO_SEALED | QZ_POJO_NONEXT)) {
        qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot add property %s, object is not extensible", name));
        return 1;
    }
    return 0;
}

static int qz_mem_check_delete(JSContext *ctx, int64_t target, uint32_t off, const char *name, size_t nlen)
{
    qz_mem_state_t st;
    if (!qz_mem_state(ctx, target, off, name, nlen, &st)) return 0;
    if (!st.configurable) {
        qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot delete property '%s' of object", name));
        return 1;
    }
    return 0;
}

/* `delete o.f` 落在内存块上 = 槽写 undefined 句柄。物化把 undefined 槽当「非自有
 * 属性」跳过（见 qz_pojo_materialize），故 `f in o`、Object.keys、JSON 一并跟上。
 * 交 qz_tojs 只删得掉副本 → 旧值静默留着（实测 `delete o.x` 后 `x in o` 仍 true）。
 * 删除与显式 `o.f = undefined` 在本表示法里同形，是既有的表示边界，非本轮引入。*/
static void qz_slot_delete(uint32_t off, const char *name, size_t nlen)
{
    qz_pmeta_forget_extra(off, name, nlen);
    int32_t i = qz_field_index_named(name, nlen);
    if (i < 0) return;
    int32_t sz = 0;
    memcpy(&sz, (const void *)(uintptr_t)(off + 4), 4);
    uint32_t foff = (uint32_t)(i + 1) * 8u;
    if (foff + 8u > (uint32_t)sz) return;   /* 本块没有这一槽 = 删不存在的属性，无副作用 */
    int64_t u = (int64_t)0x7FF9 << 48;      /* undefined 句柄 */
    memcpy((void *)(uintptr_t)(off + foff), &u, 8);
}

/* 内存块字段槽写（POJO 与类实例同布局）。只在「访问器未命中」后调用：交 qz_tojs 的
 * **副本**写是静默丢写——程序里一旦有字面量访问器，emitter 就把全部属性写路由到
 * prop_set（usesDynAcc），POJO 从此落物化镜像（实测 `{get gv(){…}}` 删掉访问器后
 * `o.gv = 9` 读回 undefined）。无名/越界 → 返回 0，交回原路径。*/
static int qz_slot_write(uint32_t off, int32_t keyId, int64_t val)
{
    int32_t i = qz_field_index(keyId);
    if (i < 0) return 0;
    int32_t sz = 0;
    memcpy(&sz, (const void *)(uintptr_t)(off + 4), 4);
    uint32_t foff = (uint32_t)(i + 1) * 8u;
    if (foff + 8u > (uint32_t)sz) return 0;
    memcpy((void *)(uintptr_t)(off + foff), &val, 8);
    return 1;
}

/* 前向：类访问器链查找（定义于 classMeta 节）+ 类方法蹦床类型。*/
static int32_t qz_clsmeta_accessor_chain(int32_t clsId, int32_t nameStrId, int wantSet, int32_t *found);
typedef int64_t (*qz_cls_fn)(int64_t, int64_t, int64_t, int64_t, int64_t);
static int64_t qz_cls_invoke_setter(JSContext *ctx, int32_t slot, int64_t self, int64_t val);
/* ── 数组 + 闭包回调的 C 侧实现 ────────────────────────────────────────
 * 必要性：C 侧不能把 wasm 闭包物化成 JS 函数（在 QuickJS 里回调 wasm 蹦床会
 * "null function or function signature mismatch"），于是交给 JS 内建会让回调
 * 变 undefined —— 静默错值。这里直接遍历，回调走 closure_call。*/
#define QZ_NO_CALLBACK_OP (INT64_MIN)

static int qz_is_closure_like(int64_t v)
{
    uint16_t t = (uint16_t)((uint64_t)v >> 48);
    return t == 0x7FFF || t == 0x7FFB;
}

static int64_t qz_array_callback_op(int64_t recv, const char *nm, int64_t cb, int64_t seed, int argc);
/* 前向：sort/toSorted 的稳定归并（定义在 qz_array_callback_op 之后）。*/
static int64_t qz_arr_sort_op(int64_t recv, int64_t cb, int toSorted);

/* 前向：闭包分派（定义于 closure_call 节）。*/
int64_t qz_guest_closure_call(int64_t handle, int64_t a0, int64_t a1, int64_t a2,
                              int64_t a3, int64_t ovf, int64_t recv);
int g_dbg_mode = 0;
__attribute__((export_name("__set_dbg"))) void qz_set_dbg(int v) { g_dbg_mode = v; }

/* ── 运行时访问器表（Object.defineProperty / 对象字面量 getter-setter）──
 * 键 (宿主对象句柄, nameStrId)，值是 getter/setter 闭包句柄（0x7FFF|off，0=无）。
 * prop_get/prop_set 命中则经 closure_call 分派到 wasm 蹦床——C 侧无法把 wasm
 * 函数包成 JSFunction，故访问器必须由本层自己维护并分派。*/
#define QZ_ACC_CAP 128
static struct { int64_t obj; int32_t nameId; int64_t getClo, setClo; } g_accs[QZ_ACC_CAP];
static int32_t g_acc_n = 0;

static int32_t qz_acc_find(int64_t obj, int32_t nameStrId)
{
    for (int32_t i = 0; i < g_acc_n; i++)
        if (g_accs[i].obj == obj && g_accs[i].nameId == nameStrId) return i;
    return -1;
}

/* `delete o.f` 要把**自有**访问器条目一起摘掉，否则删完仍走 getter/setter。
 * 按名（字节）匹配：动态键（delete o[k]）手里只有串，没有 strId。*/
static void qz_acc_delete_named(int64_t obj, const char *name, size_t nlen)
{
    for (int32_t i = 0; i < g_acc_n; i++) {
        if (g_accs[i].obj != obj) continue;
        size_t l = 0;
        const char *nm = qz_str_by_id(g_accs[i].nameId, &l);
        if (!nm || l != nlen || memcmp(nm, name, nlen) != 0) continue;
        for (int32_t j = i; j + 1 < g_acc_n; j++) g_accs[j] = g_accs[j + 1];
        g_acc_n--;
        return;
    }
}

__attribute__((export_name("prop_set")))
void qz_guest_prop_set(int64_t obj, int32_t keyId, int64_t val)
{
    if (!g_current_rt) return;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    { int32_t cv0 = qz_clsvalue_of(obj);
      if (cv0 >= 0) { qz_class_set_static_impl(ctx, cv0, keyId, val, 1); return; } }
    JSValue o = qz_tojs(ctx, obj);
    JSValue k = qz_strval(ctx, keyId);
    /* 访问器优先：命中且有 setter → 调 setter(val)，不写底层属性 */
    { int32_t ai = qz_acc_find(obj, keyId);
      if (ai >= 0 && g_accs[ai].setClo) {
          qz_guest_closure_call(g_accs[ai].setClo, val, 0, 0, 0, QZ_UNDEF_HANDLE, obj);
          JS_FreeValue(ctx, k); JS_FreeValue(ctx, o);
          return;
      } }
    {   uint32_t aoff = 0;
        size_t klen0 = 0;
        const char *ks0 = qz_str_by_id(keyId, &klen0);
        if (ks0 && qz_mem_block_of(obj, &aoff)) {
            const qz_pmeta_t *am = qz_pmeta_find(aoff, ks0, klen0);
            if (((uint16_t)((uint64_t)obj >> 48) == 0x7FFE) && klen0 == 5 && memcmp(ks0, "stack", 5) == 0 && qz_err_stack_active(aoff)) {
                qz_err_stack_set_tagged(aoff, val);
                JS_FreeValue(ctx, k); JS_FreeValue(ctx, o);
                return;
            }
            if (((uint16_t)((uint64_t)obj >> 48) == 0x7FFE) && klen0 == 5 && memcmp(ks0, "stack", 5) == 0 && qz_err_stack_tomb(aoff)) {
                if (qz_mem_check_write(ctx, obj, aoff, ks0, klen0)) { JS_FreeValue(ctx, k); JS_FreeValue(ctx, o); return; }
                qz_err_stack_set_data(aoff, val);
                JS_FreeValue(ctx, k); JS_FreeValue(ctx, o);
                return;
            }
            if (klen0 == 5 && memcmp(ks0, "stack", 5) == 0 && am && am->is_acc == 0 && am->has_extra) {
                if (qz_mem_check_write(ctx, obj, aoff, ks0, klen0)) { JS_FreeValue(ctx, k); JS_FreeValue(ctx, o); return; }
                qz_pmeta_t *mw = qz_pmeta_find(aoff, ks0, klen0);
                if (mw) mw->val = val;
                JS_FreeValue(ctx, k); JS_FreeValue(ctx, o);
                return;
            }
            if (am && am->is_acc == 1) {
                if (!am->set_clo) qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot set property which has only a getter"));
                else qz_pmeta_invoke_acc(ctx, obj, am, 1, val);
                JS_FreeValue(ctx, k); JS_FreeValue(ctx, o);
                return;
            }
        }
    }
    /* POJO（对象字面量内存块）：写槽，不写物化副本 */
    { uint32_t moff;
      if ((uint16_t)((uint64_t)obj >> 48) == 0x7FF9 && qz_mem_block_of(obj, &moff)) {
          size_t nlen = 0;
          const char *nm = qz_str_by_id(keyId, &nlen);
          if (nm && qz_mem_check_write(ctx, obj, moff, nm, nlen)) { JS_FreeValue(ctx, k); JS_FreeValue(ctx, o); return; }
          if (nm && qz_slot_write(moff, keyId, val)) {
              JS_FreeValue(ctx, k); JS_FreeValue(ctx, o);
              return;
          }
      } }
    /* 类实例 setter：classMeta.accessors → 表槽 → 蹦床(self, val) */
    if ((uint16_t)((uint64_t)obj >> 48) == 0x7FFE) {
        int32_t dynCls = qz_dyncls_cls((uint32_t)((uint64_t)obj & 0xFFFFFFFFu));
        if (dynCls >= 0) {
            /* 类值的属性写 = 静态属性写（JS：C.x = v 落在接收者类自有静态）*/
            int32_t found = 0;
            int32_t slot = qz_clsmeta_static_accessor_chain(dynCls, keyId, 1, &found);
            if (found) {
                if (slot > 0) qz_cls_invoke_setter(ctx, slot, obj, val);
            } else {
                qz_guest_static_set(dynCls, keyId, val);
            }
            JS_FreeValue(ctx, k); JS_FreeValue(ctx, o);
            return;
        }
        int32_t clsId; memcpy(&clsId, (const unsigned char *)(uintptr_t)(uint32_t)(uint64_t)obj, 4);
        int32_t found = 0;
        int32_t slot = qz_clsmeta_accessor_chain(clsId, keyId, 1, &found);
        if (found) {
            JS_FreeValue(ctx, k); JS_FreeValue(ctx, o);
            if (slot > 0) qz_cls_invoke_setter(ctx, slot, obj, val);
            return;
        }
        /* 字段写：与 prop_get 对称。越界写静默丢弃（实例 size 是编译期定值）。*/
        int32_t fi = qz_field_index(keyId);
        if (fi >= 0) {
            uint32_t inst = (uint32_t)((uint64_t)obj & 0xFFFFFFFFu);
            int32_t sz = 0;
            if (inst >= 8) memcpy(&sz, (const void *)(uintptr_t)(inst + 4), 4);
            uint32_t foff = (uint32_t)(fi + 1) * 8;
            if (inst >= 8 && foff + 8 <= (uint32_t)sz) {
                size_t nlen = 0;
                const char *nm = qz_str_by_id(keyId, &nlen);
                if (nm && qz_mem_check_write(ctx, obj, inst, nm, nlen)) { JS_FreeValue(ctx, k); JS_FreeValue(ctx, o); return; }
                memcpy((void *)(uintptr_t)(inst + foff), &val, 8);
                JS_FreeValue(ctx, k); JS_FreeValue(ctx, o); return;
            }
        }
    }
    {   /* 内存块未知/越界字段 → extra（与宿主档 extras 对齐），不再落物化副本静默丢写 */
        uint32_t moff = 0;
        if (qz_mem_block_of(obj, &moff)) {
            size_t nlen = 0;
            const char *nm = qz_str_by_id(keyId, &nlen);
            if (nm) {
                if (qz_mem_check_write(ctx, obj, moff, nm, nlen)) { JS_FreeValue(ctx, k); JS_FreeValue(ctx, o); return; }
                qz_extra_set(moff, nm, nlen, val);
                JS_FreeValue(ctx, k); JS_FreeValue(ctx, o); return;
            }
        }
    }
    if (JS_IsNull(o) || JS_IsUndefined(o)) {
        size_t klen_n = 0;
        const char *kstr = qz_str_by_id(keyId, &klen_n);
        JS_ThrowTypeError(ctx, "cannot set property '%s' of %s", kstr ? kstr : "?",
                          JS_IsNull(o) ? "null" : "undefined");
        JSValue ex = JS_GetException(ctx);
        if (!JS_IsException(ex)) qz_set_throw(ctx, ex); else JS_FreeValue(ctx, ex);
        JS_FreeValue(ctx, k); JS_FreeValue(ctx, o);
        return;
    }
    qz_set_prop_key(ctx, o, k, qz_tojs(ctx, val));
    JS_FreeValue(ctx, o); JS_FreeValue(ctx, k);
}

__attribute__((export_name("prop_delete")))
void qz_guest_prop_delete(int64_t obj, int32_t keyId)
{
    if (!g_current_rt) return;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    int32_t clsVal = qz_clsvalue_of(obj);   // 类值：删静态属性，不能当对象物化
    if (clsVal >= 0) { qz_static_delete(ctx, clsVal, keyId); return; }
    size_t klen = 0;
    const char *knm = qz_str_by_id(keyId, &klen);
    if (knm) qz_acc_delete_named(obj, knm, klen);   /* 自有访问器条目随删除一起摘除 */
    uint32_t moff;
    if (knm && qz_mem_block_of(obj, &moff)) {
        if (qz_mem_check_delete(ctx, obj, moff, knm, klen)) return;
        qz_slot_delete(moff, knm, klen);
        if (((uint16_t)((uint64_t)obj >> 48) == 0x7FFE) && klen == 5 && memcmp(knm, "stack", 5) == 0 && qz_err_inst_off(moff)) qz_err_stack_delete_mark(moff);
        JSValue mo = qz_tojs(ctx, obj);   /* 同步物化副本：移除显式键名单并删属性 */
        if (JS_IsObject(mo)) {
            qz_keys_del_name(ctx, mo, knm, klen);
            JSAtom atom = JS_NewAtomLen(ctx, knm, klen);
            if (atom != JS_ATOM_NULL) { JS_DeleteProperty(ctx, mo, atom, 0); JS_FreeAtom(ctx, atom); }
        }
        JS_FreeValue(ctx, mo);
        return;
    }
    JSValue o = qz_tojs(ctx, obj);
    JSValue k = qz_strval(ctx, keyId);
    if (JS_IsObject(o) && !JS_IsSymbol(k)) {
        const char *ks = JS_ToCString(ctx, k);
        if (ks) {
            JSAtom atom = JS_NewAtom(ctx, ks);
            if (atom != JS_ATOM_NULL) {
                int del = JS_DeleteProperty(ctx, o, atom, 0);
                if (del == 0) qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot delete property '%s' of object", ks));
                JS_FreeAtom(ctx, atom);
            }
            JS_FreeCString(ctx, ks);
        }
    }
    JS_FreeValue(ctx, o); JS_FreeValue(ctx, k);
}

/* length_of(v)→i64：.length（字符串码元数 / 数组长度）。*/
__attribute__((export_name("length_of")))
int64_t qz_guest_length_of(int64_t v)
{
    if (!g_current_rt) return v;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return v;
    JSValue o = qz_tojs(ctx, v);
    JSValue lv = JS_GetPropertyStr(ctx, o, "length");
    double f = 0; JS_ToFloat64(ctx, &f, lv);
    JSValue vr = JS_NewFloat64(ctx, f);
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, o); JS_FreeValue(ctx, lv); JS_FreeValue(ctx, vr);
    return r;
}

__attribute__((export_name("get_index")))
int64_t qz_guest_get_index(int64_t obj, int64_t key)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    { JSValue kk0 = qz_tojs(ctx, key);
      if (JS_IsSymbol(kk0)) {
          uint32_t moff = 0;
          if (qz_mem_block_of(obj, &moff)) {
              qz_sym_state_t st; qz_symprop_state(moff, kk0, &st);
              int64_t rv = QZ_UNDEF_HANDLE;
              if (st.exists) {
                  qz_symprop_t *rec = qz_symprop_find(moff, kk0);
                  rv = st.is_acc ? (st.get_clo ? qz_symprop_invoke_acc(ctx, obj, rec, 0, 0) : QZ_UNDEF_HANDLE) : st.val;
                  JS_FreeValue(ctx, kk0);
                  return rv;
              }
              if ((uint16_t)((uint64_t)obj >> 48) == 0x7FFE) {
                  int32_t sid = qz_sym_meta_sid(ctx, kk0);
                  if (sid >= 0) {
                      JS_FreeValue(ctx, kk0);
                      return qz_guest_prop_get(obj, sid);
                  }
              }
              JS_FreeValue(ctx, kk0);
              return rv;
          }
      }
      JS_FreeValue(ctx, kk0); }
    /* 字符串键：内存块（POJO/实例）先按字段名直接读槽，再按字符串表 id 复用
     * prop_get 的全部分支（访问器、类值等）。经 qz_tojs 物化的副本拿不到闭包值：
     * o["f"] 曾对持有闭包的字段返回 undefined，而 o.f 正常。字段名可能不在字符串表里
     * （属性名走字段表），所以不能只靠 qz_str_id_of。 */
    { JSValue kk = qz_tojs(ctx, key);
      if (JS_IsString(kk)) {
          size_t klen = 0;
          const char *ks = JS_ToCStringLen(ctx, &klen, kk);
          int32_t kid = ks ? qz_str_id_of(ks, klen) : -1;
          if (kid >= 0) { JS_FreeCString(ctx, ks); JS_FreeValue(ctx, kk); return qz_guest_prop_get(obj, kid); }
          uint32_t moff = 0;
          if (ks && ((uint16_t)((uint64_t)obj >> 48) == 0x7FF9 || (uint16_t)((uint64_t)obj >> 48) == 0x7FFE)
              && qz_mem_block_of(obj, &moff)) {
                  if (((uint16_t)((uint64_t)obj >> 48) == 0x7FFE) && klen == 5 && memcmp(ks, "stack", 5) == 0 && qz_err_stack_active(moff)) {
                  JSValue sv = qz_err_stack_get_js(ctx, moff);
                  int64_t rv = qz_ret(ctx, sv);
                  JS_FreeValue(ctx, sv);
                  JS_FreeCString(ctx, ks); JS_FreeValue(ctx, kk);
                  return rv;
              }
              const qz_pmeta_t *am = qz_pmeta_find(moff, ks, klen);
              if (am && am->is_acc == 1) {
                  int64_t rv = qz_pmeta_invoke_acc(ctx, obj, am, 0, 0);
                  JS_FreeCString(ctx, ks); JS_FreeValue(ctx, kk);
                  return rv;
              }
              if (am && am->is_acc == 0 && am->has_extra) {
                  JS_FreeCString(ctx, ks); JS_FreeValue(ctx, kk);
                  return am->val;
              }
              int32_t fi = qz_field_index_named(ks, klen);
              if (fi >= 0) {
                  int32_t sz = 0;
                  memcpy(&sz, (const void *)(uintptr_t)(moff + 4), 4);
                  uint32_t foff = (uint32_t)(fi + 1) * 8u;
                  if (foff + 8u <= (uint32_t)sz) {
                      int64_t fv = 0;
                      memcpy(&fv, (const void *)(uintptr_t)(moff + foff), 8);
                      JS_FreeCString(ctx, ks); JS_FreeValue(ctx, kk);
                      return fv;
                  }
              }
          }
          JS_FreeCString(ctx, ks);
      }
      JS_FreeValue(ctx, kk); }
    { int32_t cvI = qz_clsvalue_of(obj);
      if (cvI >= 0) {
          JSValue kk = qz_tojs(ctx, key);
          int32_t sid = qz_class_key_sid(ctx, cvI, kk);
          JS_FreeValue(ctx, kk);
          int found = 0;
          int64_t rv = sid != -1 ? qz_class_get_prop(ctx, cvI, sid, obj, &found) : QZ_UNDEF_HANDLE;
          return found ? rv : QZ_UNDEF_HANDLE;
      } }
    JSValue o = qz_tojs(ctx, obj), k = qz_tojs(ctx, key);
    JSValue vr = qz_get_prop_key(ctx, o, k);
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, o); JS_FreeValue(ctx, k); JS_FreeValue(ctx, vr);
    return r;
}

__attribute__((export_name("set_index")))
void qz_guest_set_index(int64_t obj, int64_t key, int64_t val)
{
    if (!g_current_rt) return;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    { int32_t cvI = qz_clsvalue_of(obj);
      if (cvI >= 0) {
          JSValue kk = qz_tojs(ctx, key);
          int32_t sid = qz_class_key_sid(ctx, cvI, kk);
          JS_FreeValue(ctx, kk);
          if (sid != -1) qz_class_set_static_impl(ctx, cvI, sid, val, 1);
          else qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot set property on class value"));
          return;
      } }
    /* 符号键（POJO/实例内存块）→ 符号属性旁表，独立于字符串字段槽。*/
    {
        uint32_t soff = 0;
        if (qz_mem_block_of(obj, &soff)) {
            JSValue k0 = qz_tojs(ctx, key);
            if (JS_IsSymbol(k0)) {
                qz_sym_state_t st; qz_symprop_state(soff, k0, &st);
                if (st.exists) {
                    if (st.is_acc) {
                        if (!st.set_clo) qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot set property which has only a getter"));
                        else qz_symprop_invoke_acc(ctx, obj, qz_symprop_find(soff, k0), 1, val);
                    } else if (!st.writable) {
                        qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot assign to read only property"));
                    } else {
                        qz_symprop_t *rec = qz_symprop_find(soff, k0);
                        if (rec) rec->val = val;
                    }
                } else {
                    int pflags = qz_pojo_flags(soff);
                    if (pflags & (QZ_POJO_FROZEN | QZ_POJO_SEALED | QZ_POJO_NONEXT)) {
                        qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot add property, object is not extensible"));
                    } else {
                        qz_symprop_t *rec = qz_symprop_upsert(ctx, soff, k0);
                        if (rec) { rec->is_acc = 0; rec->val = val; rec->writable = 1; rec->enumerable = 1; rec->configurable = 1; }
                    }
                }
                JS_FreeValue(ctx, k0);
                return;
            }
            JS_FreeValue(ctx, k0);
        }
    }
    if ((uint16_t)((uint64_t)obj >> 48) == 0x7FFB) {
        JSValue o = qz_tojs(ctx, obj);
        JSValue k = qz_tojs(ctx, key);
        JSValue v = qz_tojs(ctx, val);
        JSAtom a = JS_ValueToAtom(ctx, k);
        if (a != JS_ATOM_NULL) {
            int rc = JS_SetProperty(ctx, o, a, v);
            if (rc < 0) qz_set_throw(ctx, JS_GetException(ctx));
            JS_FreeAtom(ctx, a);
        } else {
            JS_FreeValue(ctx, v);
        }
        qz_arr_writeback((uint32_t)((uint64_t)obj & 0xFFFFFFFFu), o);
        JS_FreeValue(ctx, o);
        JS_FreeValue(ctx, k);
        return;
    }
    /* POJO 内存块：物化副本写回不去，必须按全局字段表写块。
     * 未命中字段表时没有 extras 机制（JS 宿主档有）：loud，不静默丢弃。*/
    uint32_t moff = 0;
    if ((uint16_t)((uint64_t)obj >> 48) == 0x7FF9 && qz_mem_block_of(obj, &moff)) {
        JSValue k0 = qz_tojs(ctx, key);
        size_t knlen = 0;
        const char *knm = JS_ToCStringLen(ctx, &knlen, k0);
        char nmbuf[128];
        int32_t fi = -1;
        if (knm) {
            size_t cp = knlen < sizeof(nmbuf) - 1 ? knlen : sizeof(nmbuf) - 1;
            memcpy(nmbuf, knm, cp); nmbuf[cp] = '\0';
            if (((uint16_t)((uint64_t)obj >> 48) == 0x7FFE) && cp == 5 && memcmp(nmbuf, "stack", 5) == 0) {
                if (qz_err_stack_active(moff)) {
                    JS_FreeCString(ctx, knm); JS_FreeValue(ctx, k0);
                    qz_err_stack_set_tagged(moff, val);
                    return;
                }
                if (qz_err_stack_tomb(moff)) {
                    if (qz_mem_check_write(ctx, obj, moff, nmbuf, cp)) { JS_FreeCString(ctx, knm); JS_FreeValue(ctx, k0); return; }
                    JS_FreeCString(ctx, knm); JS_FreeValue(ctx, k0);
                    qz_err_stack_set_data(moff, val);
                    return;
                }
            }
            const qz_pmeta_t *am = qz_pmeta_find(moff, nmbuf, cp);
            if (am && cp == 5 && memcmp(nmbuf, "stack", 5) == 0 && am->is_acc == 0 && am->has_extra) {
                if (qz_mem_check_write(ctx, obj, moff, nmbuf, cp)) { JS_FreeCString(ctx, knm); JS_FreeValue(ctx, k0); return; }
                qz_pmeta_t *mw = qz_pmeta_find(moff, nmbuf, cp);
                if (mw) mw->val = val;
                JS_FreeCString(ctx, knm); JS_FreeValue(ctx, k0);
                return;
            }
            if (am && am->is_acc == 1) {
                JS_FreeCString(ctx, knm); JS_FreeValue(ctx, k0);
                if (!am->set_clo) qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot set property which has only a getter"));
                else qz_pmeta_invoke_acc(ctx, obj, am, 1, val);
                return;
            }
            fi = qz_field_index_named(nmbuf, cp);
            if (knlen && qz_mem_check_write(ctx, obj, moff, nmbuf, cp)) {
                JS_FreeCString(ctx, knm); JS_FreeValue(ctx, k0);
                return;
            }
        }
        JS_FreeCString(ctx, knm);
        JS_FreeValue(ctx, k0);
        int32_t sz = 0;
        memcpy(&sz, (const void *)(uintptr_t)(moff + 4), 4);
        uint32_t foff = (uint32_t)(fi + 1) * 8u;
        if (fi >= 0 && foff + 8u <= (uint32_t)sz) {
            memcpy((void *)(uintptr_t)(moff + foff), &val, 8);
            return;
        }
        if (knlen) { qz_extra_set(moff, nmbuf, knlen, val); return; }
        qz_set_throw(ctx, JS_NewTypeError(ctx, "dynamic key write: empty property name"));
        return;
    }
    JSValue o = qz_tojs(ctx, obj), k = qz_tojs(ctx, key);
    qz_set_prop_key(ctx, o, k, qz_tojs(ctx, val));
    JS_FreeValue(ctx, o); JS_FreeValue(ctx, k);
}

/* delete_index(o,k)→tagged bool。arr_delete_index 同语义（JS 数组 delete 即留洞）。*/
__attribute__((export_name("delete_index")))
int64_t qz_guest_delete_index(int64_t obj, int64_t key)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    { int32_t cvI = qz_clsvalue_of(obj);
      if (cvI >= 0) {
          JSValue kk = qz_tojs(ctx, key);
          int32_t sid = qz_class_key_sid(ctx, cvI, kk);
          JS_FreeValue(ctx, kk);
          int ok = sid != -1 ? qz_class_delete_static_impl(ctx, cvI, sid, 1) : 1;
          JSValue vr = JS_NewBool(ctx, ok);
          int64_t rv = qz_ret(ctx, vr);
          JS_FreeValue(ctx, vr);
          return rv;
      } }
    { JSValue k0 = qz_tojs(ctx, key);
      if (JS_IsSymbol(k0)) {
          uint32_t off = 0;
          if (qz_mem_block_of(obj, &off)) {
              if (qz_symprop_find(off, k0)) {
                  qz_sym_state_t st; qz_symprop_state(off, k0, &st);
                  if (!st.configurable) {
                      JS_FreeValue(ctx, k0);
                      qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot delete property of object"));
                      return 0;
                  }
                  qz_symprop_remove(ctx, off, k0);
              }
              JS_FreeValue(ctx, k0);
              JSValue vr = JS_NewBool(ctx, 1);
              int64_t r = qz_ret(ctx, vr);
              JS_FreeValue(ctx, vr);
              return r;
          }
      }
      JS_FreeValue(ctx, k0); }
    /* 内存承载的接收者先在本层处理：物化后 JS_DeleteProperty 只删得掉副本/镜像，
     * 原块与元素槽纹丝不动（实测 `delete o.x` 后 `x in o` 仍 true、`delete a[1]`
     * 后 `1 in a` 仍 true）——静默错值。数组元素写 undefined 句柄即留洞。*/
    {
        JSValue k0 = qz_tojs(ctx, key);
        size_t knlen = 0;
        const char *knm = JS_ToCStringLen(ctx, &knlen, k0);
        JS_FreeValue(ctx, k0);
        if (knm) {
            uint16_t tag = (uint16_t)((uint64_t)obj >> 48);
            uint32_t low = (uint32_t)((uint64_t)obj & 0xFFFFFFFFu);
            int done = 0;
            if (tag == 0x7FFB) {
                int32_t alen = 0, dataOff = 0;
                memcpy(&alen, (const void *)(uintptr_t)low, 4);
                memcpy(&dataOff, (const void *)(uintptr_t)(low + 8), 4);
                int32_t idx = -1;
                if (knlen > 0 && knlen <= 7) {
                    int32_t v = 0, all = 1;
                    for (size_t i = 0; i < knlen; i++) {
                        if (knm[i] < '0' || knm[i] > '9') { all = 0; break; }
                        v = v * 10 + (knm[i] - '0');
                    }
                    if (all) idx = v;
                }
                if (dataOff && idx >= 0 && idx < alen) {
                    int64_t u = (int64_t)0x7FF9000000000002ULL;
                    memcpy((void *)(uintptr_t)((uint32_t)dataOff + (uint32_t)idx * 8u), &u, 8);
                    done = 1;
                }
            } else {
                uint32_t moff;
                if (qz_mem_block_of(obj, &moff)) {
                    if (qz_mem_check_delete(ctx, obj, moff, knm, knlen)) {
                        JS_FreeCString(ctx, knm);
                        return 0;
                    }
                    qz_acc_delete_named(obj, knm, knlen);
                    qz_slot_delete(moff, knm, knlen);
                    if (((uint16_t)((uint64_t)obj >> 48) == 0x7FFE) && knlen == 5 && memcmp(knm, "stack", 5) == 0 && qz_err_inst_off(moff)) qz_err_stack_delete_mark(moff);
                    JSValue mo = qz_tojs(ctx, obj);   /* 同步物化副本：移除显式键名单并删属性 */
                    if (JS_IsObject(mo)) {
                        qz_keys_del_name(ctx, mo, knm, knlen);
                        JSAtom atom = JS_NewAtomLen(ctx, knm, knlen);
                        if (atom != JS_ATOM_NULL) { JS_DeleteProperty(ctx, mo, atom, 0); JS_FreeAtom(ctx, atom); }
                    }
                    JS_FreeValue(ctx, mo);
                    done = 1;
                }
            }
            JS_FreeCString(ctx, knm);
            if (done) {
                JSValue vr = JS_NewBool(ctx, 1);   /* JS：非自有/不存在的属性 delete 也返回 true */
                int64_t r = qz_ret(ctx, vr);
                JS_FreeValue(ctx, vr);
                return r;
            }
        }
    }
    JSValue o = qz_tojs(ctx, obj), k = qz_tojs(ctx, key);
    int ok = 1;
    if (JS_IsObject(o)) {
        JSAtom atom = JS_ValueToAtom(ctx, k);
        if (atom != JS_ATOM_NULL) {
            int del = JS_DeleteProperty(ctx, o, atom, 0);
            if (del == 0) {
                qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot delete property of object"));
                ok = 0;
            } else ok = del > 0;
            JS_FreeAtom(ctx, atom);
        } else JS_FreeValue(ctx, JS_GetException(ctx));
    }
    JSValue vr = JS_NewBool(ctx, ok);
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, o); JS_FreeValue(ctx, k); JS_FreeValue(ctx, vr);
    return r;
}

__attribute__((export_name("arr_delete_index")))
int64_t qz_guest_arr_delete_index(int64_t arr, int64_t key)
{
    return qz_guest_delete_index(arr, key);
}

__attribute__((export_name("elem_get_guard")))
int64_t qz_guest_elem_get_guard(int64_t obj, int64_t key)
{
    return qz_guest_get_index(obj, key);
}

__attribute__((export_name("obj_new")))
int64_t qz_guest_obj_new(void)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    JSValue o = JS_NewObject(ctx);
    int64_t r = qz_ret(ctx, o);
    JS_FreeValue(ctx, o);
    return r;
}

/* obj_merge(dst, src)：{...src}——自有可枚举字符串键，后者覆盖。*/
__attribute__((export_name("obj_merge")))
void qz_guest_obj_merge(int64_t dst, int64_t src)
{
    if (!g_current_rt) return;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    { int32_t scls = qz_clsvalue_of(src);
      if (scls >= 0) { qz_class_assign_into(ctx, dst, scls); return; } }
    JSValue s = qz_tojs(ctx, src);
    if (!JS_IsObject(s)) {
        if (JS_IsNull(s) || JS_IsUndefined(s)) { JS_FreeValue(ctx, s); return; }
        JSValue boxed = JS_ToObject(ctx, s);
        JS_FreeValue(ctx, s);
        if (JS_IsException(boxed)) { JS_FreeValue(ctx, JS_GetException(ctx)); return; }
        s = boxed;
    }
    uint32_t doff = 0;
    int dstBlock = qz_mem_block_of(dst, &doff);
    JSValue d = dstBlock ? JS_UNDEFINED : qz_tojs(ctx, dst);
    JSPropertyEnum *tab = NULL;
    uint32_t n = 0;
    if (JS_GetOwnPropertyNames(ctx, &tab, &n, s,
            JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_ENUM_ONLY) == 0) {
        for (uint32_t i = 0; i < n; i++) {
            JSValue v = JS_GetProperty(ctx, s, tab[i].atom);
            JSValue kv = JS_AtomToValue(ctx, tab[i].atom);
            if (JS_IsSymbol(kv)) {
                if (dstBlock) {
                    int64_t tv = qz_ret(ctx, v);
                    qz_symprop_t *rec = qz_symprop_upsert(ctx, doff, kv);
                    if (rec) {
                        rec->is_acc = 0; rec->get_clo = 0; rec->set_clo = 0;
                        rec->val = tv; rec->writable = 1; rec->enumerable = 1; rec->configurable = 1;
                    }
                    JS_FreeValue(ctx, v);
                } else {
                    JS_SetProperty(ctx, d, tab[i].atom, v);   /* 接管 v */
                }
            } else if (dstBlock) {
                size_t klen = 0;
                const char *ks = JS_AtomToCStringLen(ctx, &klen, tab[i].atom);
                if (ks) {
                    int64_t tv = qz_ret(ctx, v);
                    int32_t fi = qz_field_index_named(ks, klen);
                    int32_t sz = 0; memcpy(&sz, (const void *)(uintptr_t)(doff + 4), 4);
                    uint32_t foff = (uint32_t)(fi + 1) * 8u;
                    if (fi >= 0 && foff + 8u <= (uint32_t)sz) {
                        memcpy((void *)(uintptr_t)(doff + foff), &tv, 8);
                    } else {
                        qz_extra_set(doff, ks, klen, tv);
                    }
                    JS_FreeCString(ctx, ks);
                }
                JS_FreeValue(ctx, v);
            } else {
                JS_SetProperty(ctx, d, tab[i].atom, v);   /* 接管 v */
            }
            JS_FreeValue(ctx, kv);
            JS_FreeAtom(ctx, tab[i].atom);
        }
        js_free(ctx, tab);
    }
    JS_FreeValue(ctx, d); JS_FreeValue(ctx, s);
}

/* merge_symbols(dst,src)：展开快路径的符号键增量复制（只复制 own enumerable symbol）。*/
__attribute__((export_name("merge_symbols")))
void qz_guest_merge_symbols(int64_t dst, int64_t src)
{
    if (!g_current_rt) return;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    { int32_t scls = qz_clsvalue_of(src);
      if (scls >= 0) { qz_class_assign_into(ctx, dst, scls); return; } }
    JSValue s = qz_tojs(ctx, src);
    if (!JS_IsObject(s)) { JS_FreeValue(ctx, s); return; }
    uint32_t doff = 0;
    int dstBlock = qz_mem_block_of(dst, &doff);
    JSValue d = dstBlock ? JS_UNDEFINED : qz_tojs(ctx, dst);
    JSPropertyEnum *tab = NULL;
    uint32_t n = 0;
    if (JS_GetOwnPropertyNames(ctx, &tab, &n, s, JS_GPN_SYMBOL_MASK | JS_GPN_ENUM_ONLY) == 0) {
        for (uint32_t i = 0; i < n; i++) {
            JSValue v = JS_GetProperty(ctx, s, tab[i].atom);
            if (dstBlock) {
                JSValue kv = JS_AtomToValue(ctx, tab[i].atom);
                int64_t tv = qz_ret(ctx, v);
                qz_symprop_t *rec = qz_symprop_upsert(ctx, doff, kv);
                if (rec) {
                    rec->is_acc = 0; rec->get_clo = 0; rec->set_clo = 0;
                    rec->val = tv; rec->writable = 1; rec->enumerable = 1; rec->configurable = 1;
                }
                JS_FreeValue(ctx, kv);
                JS_FreeValue(ctx, v);
            } else JS_SetProperty(ctx, d, tab[i].atom, v);
            JS_FreeAtom(ctx, tab[i].atom);
        }
        js_free(ctx, tab);
    }
    JS_FreeValue(ctx, d); JS_FreeValue(ctx, s);
}

/* arr_cache_push/pop：发射器快路径直接改 wasm 数组内存，这里把同一数组对象
 * 缓存的 JS 数组（被 values()/ArrayIterator 等持有）同步到新长度。 */
__attribute__((export_name("arr_cache_push")))
void qz_guest_arr_cache_push(int32_t off, int64_t val, int32_t newlen)
{
    if (!g_current_rt || newlen <= 0) return;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    for (int i = 0; i < g_arr_cache_n; i++) {
        if (g_arr_cache[i].off == (uint32_t)off && !JS_IsUndefined(g_arr_cache[i].js)) {
            JS_SetPropertyUint32(ctx, g_arr_cache[i].js, (uint32_t)(newlen - 1), qz_tojs(ctx, val));
            return;
        }
    }
}
__attribute__((export_name("arr_cache_pop")))
void qz_guest_arr_cache_pop(int32_t off, int32_t newlen)
{
    if (!g_current_rt) return;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    for (int i = 0; i < g_arr_cache_n; i++) {
        if (g_arr_cache[i].off == (uint32_t)off && !JS_IsUndefined(g_arr_cache[i].js)) {
            JS_SetPropertyStr(ctx, g_arr_cache[i].js, "length", JS_NewInt32(ctx, newlen));
            return;
        }
    }
}

/* arr_set_len(a,n)→i64：设 length（截断/扩容）。*/
__attribute__((export_name("arr_set_len")))
int64_t qz_guest_arr_set_len(int64_t arr, int64_t n)
{
    if (!g_current_rt) return arr;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return arr;
    JSValue a = qz_tojs(ctx, arr), nv = qz_tojs(ctx, n);
    double f = 0; JS_ToFloat64(ctx, &f, nv);
    if (JS_IsObject(a)) JS_SetPropertyStr(ctx, a, "length", JS_NewFloat64(ctx, f));
    /* 同 arr_set_index：JS 副本改长度必须写回 wasm 内存（含扩容换块）。 */
    if (((uint64_t)arr >> 48) == 0x7FFB) qz_arr_writeback((uint32_t)(uint64_t)arr, a);
    JSValue vr = JS_NewFloat64(ctx, f);
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, a); JS_FreeValue(ctx, nv); JS_FreeValue(ctx, vr);
    return r;
}

/* arr_set_index(a,k,v)→i64：a[k]=v（越界由数组语义扩容）。
 * 越界赋值在 emitter 里走本原语（快路径只覆盖 i<len 且非负整数键），
 * 而 qz_tojs 给的是 JS 副本 → 必须写回 wasm 内存，否则 a[10]=x 静默丢失。 */
__attribute__((export_name("arr_set_index")))
int64_t qz_guest_arr_set_index(int64_t arr, int64_t key, int64_t val)
{
    if (!g_current_rt) return val;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return val;
    JSValue a = qz_tojs(ctx, arr), k = qz_tojs(ctx, key);
    double fk = 0; JS_ToFloat64(ctx, &fk, k);
    /* 数组下标：仅接受非负整数（负数/NaN/小数在 JS 里是普通属性键，不参与
     * 长度与元素布局）；(uint32_t) 强制转换对 NaN 是 UB。 */
    if (fk < 0 || !(fk == fk) || fk != (double)(uint32_t)fk) {
        JS_FreeValue(ctx, a); JS_FreeValue(ctx, k);
        return val;
    }
    JS_SetPropertyUint32(ctx, a, (uint32_t)fk, qz_tojs(ctx, val));   /* 接管 v */
    if (((uint64_t)arr >> 48) == 0x7FFB) qz_arr_writeback((uint32_t)(uint64_t)arr, a);
    JSValue vr = JS_NewFloat64(ctx, fk);
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, a); JS_FreeValue(ctx, k); JS_FreeValue(ctx, vr);
    return r;
}

/* Error 实例的隐式 stack 访问器由 fill_props 固定前置；delete 后重赋值的数据属性应落在既有字段之后，
 * 因此 emitter 的键序登记不对 Error.stack 记键（数据态由 extras 循环在末尾补）。*/
static int qz_err_skip_stack_key(int64_t obj, const char *s, size_t len)
{
    if (!s || len != 5 || memcmp(s, "stack", 5) != 0) return 0;
    uint32_t off = 0;
    if (!qz_mem_block_of(obj, &off)) return 0;
    return qz_err_inst_off(off);
}

/* ── 键序登记：隐藏数组挂私有 Symbol 键（JS 反射不可见）── */
static void qz_note_key(JSContext *ctx, JSValue obj, const char *name, size_t len)
{
    if (!JS_IsObject(obj) || !name) return;
    JSValue arr = qz_pojo_keys_get(ctx, obj);
    if (!JS_IsArray(arr)) {
        JS_FreeValue(ctx, arr);
        arr = JS_NewArray(ctx);
        if (JS_IsException(arr)) { JS_FreeValue(ctx, arr); return; }
        qz_pojo_keys_define(ctx, obj, JS_DupValue(ctx, arr));
    }
    JSValue lv = JS_GetPropertyStr(ctx, arr, "length");
    double f = 0; JS_ToFloat64(ctx, &f, lv);
    JS_FreeValue(ctx, lv);
    uint32_t n = (uint32_t)f;
    for (uint32_t i = 0; i < n; i++) {   /* 重复登记保持原位置（spread 覆盖不移动键序） */
        JSValue e = JS_GetPropertyUint32(ctx, arr, i);
        size_t elen = 0;
        const char *es = JS_ToCStringLen(ctx, &elen, e);
        int same = es && elen == len && memcmp(es, name, len) == 0;
        JS_FreeCString(ctx, es);
        JS_FreeValue(ctx, e);
        if (same) { JS_FreeValue(ctx, arr); return; }
    }
    JS_SetPropertyUint32(ctx, arr, n, JS_NewStringLen(ctx, name, len));
    JS_FreeValue(ctx, arr);
}

__attribute__((export_name("field_order")))
void qz_guest_field_order(int64_t obj, int64_t keyStr)
{
    if (!g_current_rt) return;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    JSValue o = qz_tojs(ctx, obj), k = qz_tojs(ctx, keyStr);
    size_t len = 0;
    const char *s = JS_ToCStringLen(ctx, &len, k);
    if (!qz_err_skip_stack_key(obj, s, len)) qz_note_key(ctx, o, s, len);
    JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, o); JS_FreeValue(ctx, k);
}

__attribute__((export_name("order_note")))
void qz_guest_order_note(int64_t obj, int32_t strId)
{
    if (!g_current_rt) return;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    JSValue o = qz_tojs(ctx, obj);
    size_t len = 0;
    const char *s = qz_str_by_id(strId, &len);
    if (s && !qz_err_skip_stack_key(obj, s, len)) qz_note_key(ctx, o, s, len);
    JS_FreeValue(ctx, o);
}

__attribute__((export_name("field_non_enum")))
void qz_guest_field_non_enum(int64_t obj, int32_t strId)
{
    uint32_t off = 0;
    if (!qz_mem_block_of(obj, &off)) return;
    size_t nlen = 0;
    const char *nm = qz_str_by_id(strId, &nlen);
    if (!nm) return;
    qz_pmeta_t *m = qz_pmeta_upsert(off, nm, nlen);
    if (m) m->enumerable = 0;
}

/* field_order_lit(obj,strId)：批量登记，名单以 \0 分隔。*/
__attribute__((export_name("field_order_lit")))
void qz_guest_field_order_lit(int64_t obj, int32_t strId)
{
    if (!g_current_rt) return;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    JSValue o = qz_tojs(ctx, obj);
    size_t len = 0;
    const char *s = qz_str_by_id(strId, &len);
    if (s) {
        size_t start = 0;
        for (size_t i = 0; i <= len; i++) {
            if (i == len || s[i] == '\0') {
                if (i > start && !qz_err_skip_stack_key(obj, s + start, i - start)) qz_note_key(ctx, o, s + start, i - start);
                start = i + 1;
            }
        }
    }
    JS_FreeValue(ctx, o);
}

/* 测试/诊断用：读出隐藏的显式键名单数组（JS 反射不可见的私有 Symbol 属性）。 */
__attribute__((export_name("__order_keys")))
int64_t qz_guest_order_keys(int64_t obj)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    JSValue o = qz_tojs(ctx, obj);
    JSValue arr = qz_pojo_keys_get(ctx, o);
    if (JS_IsException(arr)) { JS_FreeValue(ctx, JS_GetException(ctx)); arr = JS_UNDEFINED; }
    if (!JS_IsArray(arr)) { JS_FreeValue(ctx, arr); arr = JS_NewArray(ctx); }
    int64_t r = qz_ret(ctx, arr);
    JS_FreeValue(ctx, o);
    JS_FreeValue(ctx, arr);
    return r;
}

__attribute__((export_name("field_order_del")))
void qz_guest_field_order_del(int64_t obj, int64_t keyStr)
{
    if (!g_current_rt) return;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    JSValue o = qz_tojs(ctx, obj), k = qz_tojs(ctx, keyStr);
    size_t klen = 0;
    const char *ks = JS_ToCStringLen(ctx, &klen, k);
    if (ks) qz_keys_del_name(ctx, o, ks, klen);
    JS_FreeCString(ctx, ks);
    JS_FreeValue(ctx, o); JS_FreeValue(ctx, k);
}

/* spread_order(dst,src)：把 src 的键序补登记到 dst。*/
__attribute__((export_name("spread_order")))
void qz_guest_spread_order(int64_t dst, int64_t src)
{
    if (!g_current_rt) return;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    { int32_t scls = qz_clsvalue_of(src);
      if (scls >= 0) {
          JSValue d0 = qz_tojs(ctx, dst);
          if (JS_IsObject(d0)) {
              qz_ckey_t keys[384];
              int nk = qz_class_own_keys_list(scls, keys, 384);
              for (int ki = 0; ki < nk; ki++) {
                  if (keys[ki].is_sym) continue;
                  if (!qz_class_own_is_enum(scls, keys[ki].sid)) continue;
                  JSValue kv = qz_class_key_to_js(ctx, keys[ki]);
                  size_t kl = 0; const char *ks = JS_ToCStringLen(ctx, &kl, kv);
                  if (ks) { qz_note_key(ctx, d0, ks, kl); JS_FreeCString(ctx, ks); }
                  JS_FreeValue(ctx, kv);
              }
          }
          JS_FreeValue(ctx, d0);
          return;
      } }
    if (qz_clsvalue_of(dst) >= 0) { qz_clsval_loud(ctx, "展开到类值"); return; }
    JSValue d = qz_tojs(ctx, dst), s = qz_tojs(ctx, src);
    if (JS_IsObject(d) && JS_IsObject(s)) {
        uint32_t soff = 0;
        int srcBlock = qz_mem_block_of(src, &soff);
        JSValue arr = qz_pojo_keys_get(ctx, s);
        if (JS_IsArray(arr)) {
            JSValue lv = JS_GetPropertyStr(ctx, arr, "length");
            double f = 0; JS_ToFloat64(ctx, &f, lv);
            JS_FreeValue(ctx, lv);
            uint32_t n = (uint32_t)f;
            for (uint32_t i = 0; i < n; i++) {
                JSValue e = JS_GetPropertyUint32(ctx, arr, i);
                size_t elen = 0;
                const char *es = JS_ToCStringLen(ctx, &elen, e);
                int skip = 0;
                if (es && srcBlock) {   /* 非枚举自有属性不参与展开 */
                    const qz_pmeta_t *m = qz_pmeta_find(soff, es, elen);
                    if (m && !m->enumerable) skip = 1;
                }
                if (es && !skip) qz_note_key(ctx, d, es, elen);
                JS_FreeCString(ctx, es);
                JS_FreeValue(ctx, e);
            }
        } else {
            JSPropertyEnum *tab = NULL;
            uint32_t n = 0;
            if (JS_GetOwnPropertyNames(ctx, &tab, &n, s, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
                for (uint32_t i = 0; i < n; i++) {
                    JSValue kv = JS_AtomToValue(ctx, tab[i].atom);
                    size_t elen = 0;
                    const char *es = JS_ToCStringLen(ctx, &elen, kv);
                    if (es) { qz_note_key(ctx, d, es, elen); JS_FreeCString(ctx, es); }
                    JS_FreeValue(ctx, kv);
                    JS_FreeAtom(ctx, tab[i].atom);
                }
                js_free(ctx, tab);
            }
        }
        JS_FreeValue(ctx, arr);
    }
    JS_FreeValue(ctx, d); JS_FreeValue(ctx, s);
}

/* ── M6b PoC: to_string/string_new/object_new（字符串+对象原语）────────── */
__attribute__((export_name("to_string")))
int64_t qz_guest_to_string(int64_t a)
{
    if (!g_current_rt) return a;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return a;
    if (qz_clsvalue_of(a) >= 0) { qz_clsval_loud(ctx, "转字符串（String(C) / 模板串插值）"); return 0; }
    JSValue va = qz_tojs(ctx, a);
    size_t len = 0;
    const char *s = JS_ToCStringLen(ctx, &len, va);
    JSValue vr = s ? JS_NewStringLen(ctx, s, len) : JS_UNDEFINED;
    JS_FreeCString(ctx, s);
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, va); JS_FreeValue(ctx, vr);
    return r;
}

/* string_new(off:i32) → 句柄：off 指向 [len:i32][utf8]（emitter 字面量布局）。*/
__attribute__((export_name("string_new")))
int64_t qz_guest_string_new(int32_t off)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    const unsigned char *p = (const unsigned char *)(uintptr_t)(uint32_t)off;
    uint32_t l;
    memcpy(&l, p, 4);
    JSValue vr = JS_NewStringLen(ctx, (const char *)(p + 4), l);
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, vr);
    return r;
}

__attribute__((export_name("object_new")))
int64_t qz_guest_object_new(void)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    JSValue vr = JS_NewObject(ctx);
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, vr);
    return r;
}

/* ── M6b PoC: alloc/object_delete（memory 管理 + 对象操作）────────── */
/* alloc(i32) → i32：bump 分配。in-module 下 emitter 产物用的是自己的 bump arena，
 * 本导出仅供宿主/测试向共享内存申请临时区；返回 wasi-libc malloc 指针。*/
__attribute__((export_name("alloc")))
int32_t qz_guest_alloc(int32_t size)
{
    void *p = malloc((size_t)(uint32_t)size);
    return (int32_t)(uintptr_t)p;
}

/* Loop-level handle table reset: emitter saves g_handle_count at loop entry
 * and restores at loop exit, freeing QuickJS objects (e.g. JSON.parse results)
 * allocated within the iteration — same pattern as the bump arena reset for
 * POJOs. Without this, JSON.parse handles leak → heap exhausts at ~200 iters. */
__attribute__((export_name("save_handles")))
int32_t qz_save_handles(void)
{
    return (int32_t)g_handle_count;
}

__attribute__((export_name("restore_handles")))
void qz_restore_handles(int32_t saved)
{
    if (!g_current_rt) return;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    int s = (int)saved;
    if (s < 3) s = 3;   /* never free undefined/null/HOLE slots */
    for (int i = s; i < g_handle_count; i++)
        JS_FreeValue(ctx, g_handles[i]);
    g_handle_count = s;
}


__attribute__((export_name("object_delete")))
void qz_guest_object_delete(int64_t obj, int32_t keyId)
{
    if (!g_current_rt) return;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    JSValue o = qz_tojs(ctx, obj);
    JSValue k = qz_strval(ctx, keyId);
    size_t klen = 0;
    const char *kstr = JS_ToCStringLen(ctx, &klen, k);
    if (kstr) {
        JSAtom atom = JS_NewAtomLen(ctx, kstr, klen);
        JS_DeleteProperty(ctx, o, atom, 0);
        JS_FreeAtom(ctx, atom);
    }
    JS_FreeCString(ctx, kstr);
    JS_FreeValue(ctx, o); JS_FreeValue(ctx, k);
}

/* __set_strtab(base:i32)：宿主在首次调用原语前写入字符串表基址。
 * 表格式见 qz_str_by_id 注释（count + [off,len] 表 + 字节块）。*/
__attribute__((export_name("__set_strtab")))
void qz_guest_set_strtab(int32_t base)
{
    qz_dynstr_reset();
    g_strtab_base = (uint32_t)base;
}

/* prop_get(recv:i64, keyId:i32) → i64：通用属性读（原型链/getter/装箱）。
 * 接收者为 null/undefined → undefined，由调用点 _emitErrCheck 转 TypeError。*/
/* 前向：classMeta 方法链查找（定义于 classMeta 节）。*/
static int32_t qz_clsmeta_method_chain(int32_t clsId, int32_t nameStrId, int32_t *n_out, int32_t *foundCls);
static int64_t qz_inst_proto_prop(JSContext *ctx, JSValue o, int32_t clsId, int32_t keyId)
{
    (void)clsId;
    JSValue key = qz_meta_key_js(ctx, keyId);
    JSAtom a = JS_ValueToAtom(ctx, key);
    JS_FreeValue(ctx, key);
    if (a == JS_ATOM_NULL) return QZ_UNDEF_HANDLE;
    JSValue v = JS_GetProperty(ctx, o, a);
    JS_FreeAtom(ctx, a);
    int64_t h = qz_ret(ctx, v);
    JS_FreeValue(ctx, v);
    return h;
}
__attribute__((export_name("prop_get")))
int64_t qz_guest_prop_get(int64_t recv, int32_t keyId)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    { int32_t cv0 = qz_clsvalue_of(recv);
      if (cv0 >= 0) {
          int found = 0;
          int64_t rv = qz_class_get_prop(ctx, cv0, keyId, recv, &found);
          return found ? rv : QZ_UNDEF_HANDLE;
      } }
    JSValue o = qz_tojs(ctx, recv);
    JSValue k = qz_strval(ctx, keyId);
    { int32_t pcls = qz_class_proto_cls_of_js(ctx, o);
      if (pcls >= 0) {
          size_t kln = 0;
          const char *ksn = qz_str_by_id(keyId, &kln);
          if (ksn && kln == 11 && !memcmp(ksn, "constructor", 11)) {
              JS_FreeValue(ctx, k); JS_FreeValue(ctx, o);
              return qz_guest_class_value(pcls);
          }
      } }
    /* 访问器优先：命中则调 getter（无 getter → undefined，与 JS 语义一致） */
    { int32_t ai = qz_acc_find(recv, keyId);
      if (ai >= 0) {
          int64_t g = g_accs[ai].getClo;
          JS_FreeValue(ctx, k); JS_FreeValue(ctx, o);
          return g ? qz_guest_closure_call(g, 0, 0, 0, 0, QZ_UNDEF_HANDLE, recv) : 0;
      } }
    {   /* defineProperty 访问器（块内元数据）：优先于字段槽/类 getter */
        uint32_t aoff = 0;
        size_t klen0 = 0;
        const char *ks0 = qz_str_by_id(keyId, &klen0);
        if (ks0 && qz_mem_block_of(recv, &aoff)) {
            const qz_pmeta_t *am = qz_pmeta_find(aoff, ks0, klen0);
            if (((uint16_t)((uint64_t)recv >> 48) == 0x7FFE) && klen0 == 5 && memcmp(ks0, "stack", 5) == 0 && qz_err_stack_active(aoff)) {
                JSValue sv = qz_err_stack_get_js(ctx, aoff);
                int64_t rv = qz_ret(ctx, sv);
                JS_FreeValue(ctx, sv); JS_FreeValue(ctx, k); JS_FreeValue(ctx, o);
                return rv;
            }
            if (klen0 == 5 && memcmp(ks0, "stack", 5) == 0 && am && am->is_acc == 0 && am->has_extra) {
                JS_FreeValue(ctx, k); JS_FreeValue(ctx, o);
                return am->val;
            }
            if (am && am->is_acc == 1) {
                JS_FreeValue(ctx, k); JS_FreeValue(ctx, o);
                return qz_pmeta_invoke_acc(ctx, recv, am, 0, 0);
            }
        }
    }
    /* 类实例 getter：classMeta.accessors → 表槽 → 蹦床(self) */
    if ((uint16_t)((uint64_t)recv >> 48) == 0x7FFE) {
        int32_t clsVal = qz_clsvalue_of(recv);   // 类值（静态顶层 / 动态工厂）：低 32 位是 clsId；实例返回 -1（低 32 位是内存 offset）
        if (clsVal >= 0) {
            JS_FreeValue(ctx, k); JS_FreeValue(ctx, o);
            return QZ_UNDEF_HANDLE;   /* 已在函数入口处理 */
        }
        int32_t clsId; memcpy(&clsId, (const unsigned char *)(uintptr_t)(uint32_t)(uint64_t)recv, 4);
        /* 实例 .constructor → 自身类值。物化副本的 constructor 是 Object，动态类的
         * `o.constructor === C` 因此静默 false → 必须直接回 class_value(内存[0])。 */
        if (qz_clsvalue_of(recv) < 0) {
            size_t cnlen = 0;
            const char *cnn = qz_str_by_id(keyId, &cnlen);
            if (cnn && cnlen == 11 && !memcmp(cnn, "constructor", 11)) {
                JS_FreeValue(ctx, k); JS_FreeValue(ctx, o);
                return qz_guest_class_value(clsId);
            }
        }
        int32_t found = 0;
        int32_t slot = qz_clsmeta_accessor_chain(clsId, keyId, 0, &found);
        if (found) {
            JS_FreeValue(ctx, k); JS_FreeValue(ctx, o);
            return slot > 0 ? ((qz_cls_fn)(uintptr_t)(uint32_t)slot)(recv, 0, 0, 0, 0) : 0;
        }
        /* 字段读：全局字段表给索引 → 偏移 (idx+1)*8；越界（未赋值/无此字段）→ undefined。*/
        int32_t fi = qz_field_index(keyId);
        if (fi >= 0) {
            uint32_t inst = (uint32_t)((uint64_t)recv & 0xFFFFFFFFu);
            int32_t sz = 0;
            if (inst >= 8) memcpy(&sz, (const void *)(uintptr_t)(inst + 4), 4);
            uint32_t foff = (uint32_t)(fi + 1) * 8;
            if (inst >= 8 && foff + 8 <= (uint32_t)sz) {
                int64_t v; memcpy(&v, (const void *)(uintptr_t)(inst + foff), 8);
                /* 实例为所有全局字段分配槽，方法名也有一槽（恒未赋值 undefined）。槽未赋值
                 * 且该名是方法（`o.m` 作值）→ C 侧无法物化蹦床为可调用闭包 → loud；
                 * 已赋值字段直接返回；未赋值槽继续走 extras/原型回落。 */
                if ((uint64_t)v != ((uint64_t)0x7FF9 << 48)) { JS_FreeValue(ctx, k); JS_FreeValue(ctx, o); return v; }
                int32_t mn = 0, mown = clsId;
                int32_t mslot = qz_clsmeta_method_chain(clsId, keyId, &mn, &mown);
                if (mslot) { int64_t h = qz_inst_proto_prop(ctx, o, mown, keyId); JS_FreeValue(ctx, k); JS_FreeValue(ctx, o); return h; }
            } else {
                int32_t mn = 0, mown = clsId;
                int32_t mslot = qz_clsmeta_method_chain(clsId, keyId, &mn, &mown);
                if (mslot) { int64_t h = qz_inst_proto_prop(ctx, o, mown, keyId); JS_FreeValue(ctx, k); JS_FreeValue(ctx, o); return h; }
            }
        }
        { int32_t mn = 0, mown = clsId;
          int32_t mslot = qz_clsmeta_method_chain(clsId, keyId, &mn, &mown);
          if (mslot) { int64_t h = qz_inst_proto_prop(ctx, o, mown, keyId); JS_FreeValue(ctx, k); JS_FreeValue(ctx, o); return h; } }
    }
    /* POJO 内存块（0x7FF9|off，off ≥ POJO 基址）：字段读内存槽，与 emitter 的
     * 直读快路径同源。此前掉到下方 JS 物化副本：闭包字段（对象方法）读成
     * undefined，o["f"] 与 o.f 结果不一致。 */
    { uint32_t moff = 0;
      if ((uint16_t)((uint64_t)recv >> 48) == 0x7FF9 && qz_mem_block_of(recv, &moff)) {
          int32_t fi = qz_field_index(keyId);
          if (fi >= 0) {
              int32_t sz = 0;
              memcpy(&sz, (const void *)(uintptr_t)(moff + 4), 4);
              uint32_t foff = (uint32_t)(fi + 1) * 8u;
              if (foff + 8u <= (uint32_t)sz) {
                  int64_t v = 0;
                  memcpy(&v, (const void *)(uintptr_t)(moff + foff), 8);
                  if ((uint64_t)v != ((uint64_t)0x7FF9 << 48)) { JS_FreeValue(ctx, k); JS_FreeValue(ctx, o); return v; }
              }
          }
      } }
    if ((uint16_t)((uint64_t)recv >> 48) == 0x7FFD) {   // 宿主承载实例：.constructor 应按 __qzClsId 回本类值（proto 链指向内建原型，原生取到 Map/Array…）
        size_t cnlen = 0;
        const char *cnn = qz_str_by_id(keyId, &cnlen);
        if (cnn && cnlen == 11 && !memcmp(cnn, "constructor", 11)) {
            JSValue cidv = JS_GetPropertyStr(ctx, o, "__qzClsId");
            int32_t cid = -1;
            if (JS_IsNumber(cidv)) { int32_t ci = -1; JS_ToInt32(ctx, &ci, cidv); cid = ci; }
            JS_FreeValue(ctx, cidv);
            if (cid >= 0) { JS_FreeValue(ctx, k); JS_FreeValue(ctx, o); return qz_guest_class_value(cid); }
        }
    }
    if ((uint16_t)((uint64_t)recv >> 48) == 0x7FFE && qz_clsvalue_of(recv) < 0) {   // Error 子类：name/message 继承自内建 Error.prototype（非自有）
        int32_t cid = 0; memcpy(&cid, (const void *)(uintptr_t)((uint32_t)((uint64_t)recv & 0xFFFFFFFFu)), 4);
        const char *ebp = qz_clsmeta_err_builtin(cid);
        if (ebp) {
            size_t klen = 0; const char *ks = qz_str_by_id(keyId, &klen);
            uint32_t roff = (uint32_t)((uint64_t)recv & 0xFFFFFFFFu);
            int explicit_key = ks && (qz_pmeta_find(roff, ks, klen) || (JS_IsObject(o) && qz_pojo_key_listed(ctx, o, ks, klen)));
            if (ks && !explicit_key && (klen == 4 && !memcmp(ks, "name", 4))) {
                JS_FreeValue(ctx, k); JS_FreeValue(ctx, o);
                return qz_ret(ctx, JS_NewString(ctx, ebp));
            }
            if (ks && !explicit_key && (klen == 7 && !memcmp(ks, "message", 7))) {
                JS_FreeValue(ctx, k); JS_FreeValue(ctx, o);
                return qz_ret(ctx, JS_NewString(ctx, ""));
            }
        }
    }
    if (JS_IsNull(o) || JS_IsUndefined(o)) {
        size_t klen_n = 0;
        const char *kstr = qz_str_by_id(keyId, &klen_n);
        JS_ThrowTypeError(ctx, "cannot read property '%s' of %s", kstr ? kstr : "?",
                          JS_IsNull(o) ? "null" : "undefined");
        JSValue ex = JS_GetException(ctx);
        if (!JS_IsException(ex)) qz_set_throw(ctx, ex); else JS_FreeValue(ctx, ex);
        JS_FreeValue(ctx, o); JS_FreeValue(ctx, k);
        return 0;
    }
    JSValue vr = JS_UNDEFINED;
    {
        size_t klen = 0;
        const char *kstr = JS_ToCStringLen(ctx, &klen, k);
        if (kstr) { vr = JS_GetPropertyStr(ctx, o, kstr); JS_FreeCString(ctx, kstr); }
    }
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, o); JS_FreeValue(ctx, k); JS_FreeValue(ctx, vr);
    return r;
}

/* ── M6b PoC: str_dup 包装 QuickJS（handle table 原语 C 实现模式验证）────── */
/* emitter 产物 import "qz" "str_dup" (i64)->i64 链接到此。
 * strRead: a = 0x7FFA | off（字符串句柄）。off = 共享 memory 偏移。
 *   memory[off..off+4] = len（LE i32），memory[off+4..off+4+len] = UTF-8。
 *   → JS_NewStringLen 创建 JSValue。
 * strWriteback: JSValue → JS_ToCStringLen → UTF-8 → malloc buffer
 *   [len:i32][utf8] → 返回 0x7FFA | new_off。
 * malloc 用 wasi-libc heap（共享 memory 区域），emitter 产物经共享 memory 可访问。
 * PoC 简化: malloc buffer 不 free（字符串句柄持久，泄漏接受）；自管 bump arena +
 * memory 布局协调（emitter STR_BUMP vs wasi-libc heap）是完整落地工程。
 * g_current_rt NULL（未经 qz_eval 流）时 fallback 返回 a（验 multi-module 链接）。 */
__attribute__((export_name("str_dup")))
int64_t qz_guest_str_dup(int64_t a)
{
    if (!g_current_rt) return a;  /* fallback: 未经 qz_eval 流 */
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return a;
    JSValue jsv = qz_tojs(ctx, a);        /* strRead: 0x7FFA|off → JSValue */
    int64_t r = qz_ret(ctx, jsv);         /* strWriteback: JSValue → 0x7FFA|new_off */
    JS_FreeValue(ctx, jsv);
    return r;
}

/* ── M6b PoC: math_floor（i32 域，Math.floor 常用 op）────────── */
__attribute__((export_name("math_floor")))
int32_t qz_guest_math_floor(int32_t x)
{
    return x;  /* i32 域 Math.floor 恒等（emitter 用 i32 数组索引场景，x 已整数） */
}

/* ── M6b PoC: bigint_binop（0x7FF8 BigInt 句柄，op+i64×2）────────── */
/* op: 0+ 1- 2* 3/ 4% 5=== 6!== 7< 8<= 9> 10>= 11~ 12& 13| 14^ 15<< 16>> 17** */
static const char qz_bigop_src[] =
    "(function(op,a,b){switch(op){"
    "case 0:return a+b;case 1:return a-b;case 2:return a*b;"
    "case 3:return a/b;case 4:return a%b;"
    "case 5:return a===b;case 6:return a!==b;case 7:return a<b;"
    "case 8:return a<=b;case 9:return a>b;case 10:return a>=b;"
    "case 11:return ~a;case 12:return a&b;case 13:return a|b;"
    "case 14:return a^b;case 15:return a<<b;case 16:return a>>b;"
    "case 17:return a**b;default:return undefined;}})";

__attribute__((export_name("bigint_binop")))
int64_t qz_guest_bigint_binop(int32_t op, int64_t a, int64_t b)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    JSValue x = qz_tojs(ctx, a);
    JSValue y = qz_tojs(ctx, b);
    JSValue fn = JS_Eval(ctx, qz_bigop_src, sizeof(qz_bigop_src) - 1, "<qz_bigop>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(fn)) {
        JSValue ex = JS_GetException(ctx);
        qz_set_throw(ctx, ex);
        JS_FreeValue(ctx, x); JS_FreeValue(ctx, y);
        return (int64_t)((uint64_t)0x7FF9 << 48);
    }
    JSValue args[3] = { JS_NewInt32(ctx, op), x, y };
    JSValue vr = JS_Call(ctx, fn, JS_UNDEFINED, 3, args);
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, fn); JS_FreeValue(ctx, x); JS_FreeValue(ctx, y);
    if (JS_IsException(vr)) {
        JSValue ex = JS_GetException(ctx);
        qz_set_throw(ctx, ex);
        return (int64_t)((uint64_t)0x7FF9 << 48);
    }
    int64_t r = qz_ret(ctx, vr);
    JS_FreeValue(ctx, vr);
    return r;
}

/* ── M6b: 闭包环境层链 ────────────────────────────────────────────
 * emitter 约定：env 句柄是 i32 索引（-1 = 根，0 = 无捕获），闭包值 = 0x7FFF|off
 * 指向 bump arena 的 [funcidx][envIdx][arity][nameStrId]。
 * 宿主维护一张层表；层内按 strId 存值，读取沿 parent 链上溯。*/
typedef struct QzEnv {
    int32_t parent;
    uint32_t count;
    uint32_t cap;
    struct { int32_t nameId; int64_t val; } *slots;
} QzEnv;

static QzEnv *g_envs = NULL;
static uint32_t g_envCount = 0, g_envCap = 0;

static void qz_env_release(void)
{
    for (uint32_t i = 1; i < g_envCount; i++) {
        QzEnv *e = &g_envs[i];
        if (e->slots) {
            JSContext *ctx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
            (void)ctx;   /* 槽存原始 tagged i64，无需 JS_FreeValue */
            free(e->slots);
        }
    }
    free(g_envs); g_envs = NULL; g_envCount = g_envCap = 0;
}

/* 取（必要时创建）层 i；索引越界返回 NULL。*/
static QzEnv *qz_env_at(uint32_t i, int create)
{
    if (i >= g_envCount) {
        if (!create || i > g_envCount + 1024) return NULL;
        if (g_envCount == 0) return NULL;                 /* 必须先 env_new 建根（索引 0） */
        while (g_envCount <= i) {
            if (g_envCount == g_envCap) {
                uint32_t ncap = g_envCap ? g_envCap * 2 : 64;
                QzEnv *n = (QzEnv *)realloc(g_envs, (size_t)ncap * sizeof(QzEnv));
                if (!n) return NULL;
                memset(n + g_envCap, 0, (size_t)(ncap - g_envCap) * sizeof(QzEnv));
                g_envs = n; g_envCap = ncap;
            }
            g_envs[g_envCount].parent = -1;
            g_envCount++;
        }
    }
    return i < g_envCount ? &g_envs[i] : NULL;
}

__attribute__((export_name("env_new")))
int64_t qz_guest_env_new(int32_t parent)
{
    if (!g_current_rt) return 0;
    if (g_envCap == 0) {
        g_envs = (QzEnv *)calloc(64, sizeof(QzEnv));
        if (!g_envs) return 0;
        g_envCap = 64;
    }
    if (g_envCount == 0) {
        /* 保留 0 号为「无环境」哨兵：emitter 用 blk=0 表示无父层。
         * 若首个真实 env 也是 0，后续 env 会把它当父层并沿链误写共享。*/
        g_envs[0].parent = -1;
        g_envs[0].count = 0;
        g_envCount = 1;
    }
    if (g_envCount == g_envCap) {
        uint32_t ncap = g_envCap * 2;
        QzEnv *n = (QzEnv *)realloc(g_envs, (size_t)ncap * sizeof(QzEnv));
        if (!n) return 0;
        memset(n + g_envCap, 0, (size_t)(ncap - g_envCap) * sizeof(QzEnv));
        g_envs = n; g_envCap = ncap;
    }
    uint32_t idx = g_envCount++;
    g_envs[idx].parent = parent;
    g_envs[idx].count = 0;
    return (int64_t)idx;
}

__attribute__((export_name("env_def")))
void qz_guest_env_def(int32_t envIdx, int32_t nameId, int64_t val)
{
    if (!g_current_rt) return;
    if (envIdx <= 0) return;   /* 0 = 无环境哨兵，不能被真实写入污染 */
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    QzEnv *e = qz_env_at((uint32_t)envIdx, 0);
    if (!e) return;
    for (uint32_t k = 0; k < e->count; k++) {
        if (e->slots[k].nameId == nameId) { e->slots[k].val = val; return; }   /* 存原始 tagged i64，保 instance/闭包身份 */
    }
    if (e->count == e->cap) {
        uint32_t ncap = e->cap ? e->cap * 2 : 8;
        void *n = realloc(e->slots, (size_t)ncap * sizeof(*e->slots));
        if (!n) return;
        e->slots = n; e->cap = ncap;
    }
    e->slots[e->count].nameId = nameId;
    e->slots[e->count].val = val;
    e->count++;
}

/* 沿 parent 链查名字；找到返回 1 并写出值。*/
static int qz_env_lookup(JSContext *ctx, int32_t envIdx, int32_t nameId, int64_t *out)
{
    int32_t i = envIdx;
    int guard = 0;
    while (i >= 0 && (uint32_t)i < g_envCount && guard++ < 4096) {
        QzEnv *e = &g_envs[i];
        for (uint32_t k = 0; k < e->count; k++) {
            if (e->slots[k].nameId == nameId) { *out = e->slots[k].val; return 1; }
        }
        i = e->parent;
    }
    return 0;
}

__attribute__((export_name("env_get")))
int64_t qz_guest_env_get(int32_t envIdx, int32_t nameId)
{
    if (!g_current_rt) return 0;
    if (envIdx <= 0) return (int64_t)0x7FF9000000000000LL;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    int64_t v = 0;
    if (!qz_env_lookup(ctx, envIdx, nameId, &v)) return (int64_t)0x7FF9000000000000LL;
    return v;   /* 原始 tagged i64，保身份 */
}

__attribute__((export_name("env_set")))
void qz_guest_env_set(int32_t envIdx, int32_t nameId, int64_t val)
{
    if (!g_current_rt) return;
    if (envIdx <= 0) return;   /* 0 = 无环境哨兵 */
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    int32_t i = envIdx, guard = 0;
    while (i >= 0 && (uint32_t)i < g_envCount && guard++ < 4096) {
        QzEnv *e = &g_envs[i];
        for (uint32_t k = 0; k < e->count; k++) {
            if (e->slots[k].nameId == nameId) { e->slots[k].val = val; return; }   /* 原始 tagged i64 */
        }
        i = e->parent;
    }
    /* 未找到：写进最内层（JS 语义上的隐式全局在 AOT 中即当前层）*/
    qz_guest_env_def(envIdx, nameId, val);
}

/* ── M6b: 迭代协议、字符串/正则/对象杂项 ───────────────────────────
 * 迭代器状态存宿主句柄表（0x7FF9 低 32 位 = 索引）：每项持有 iterator 对象
 * 与其 next 方法，pull 一次调 next，val 取当前结果。*/
typedef struct QzIter {
    JSValue iter;      /* 迭代器对象 */
    JSValue next;      /* 其 next 方法 */
    JSValue cur;       /* 最近一次 next 的 result.value */
    int done;
} QzIter;

static QzIter *g_iters = NULL;
static uint32_t g_iterCount = 0, g_iterCap = 0;

static int qz_iter_slot(uint32_t idx, QzIter **out)
{
    if (idx >= g_iterCount) return 0;
    *out = &g_iters[idx];
    return 1;
}

/* 取迭代器方法：v[Symbol.iterator]() → iterator 对象。*/
static JSValue qz_get_iterator(JSContext *ctx, JSValueConst v)
{
    /* quickjs.h 不导出 atom 枚举：取全局 Symbol.iterator 值，再用 JS_GetProperty 查
     * symbol 键（JS_GetProperty 接受 JSValue atom 形式，Symbol atom 由 JS_ValueToAtom 得到）。*/
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue symC = JS_GetPropertyStr(ctx, g, "Symbol");
    JSValue symIt = JS_GetPropertyStr(ctx, symC, "iterator");
    JS_FreeValue(ctx, symC); JS_FreeValue(ctx, g);
    if (!JS_IsSymbol(symIt)) { JS_FreeValue(ctx, symIt); return JS_ThrowTypeError(ctx, "value is not iterable"); }
    JSAtom atom = JS_ValueToAtom(ctx, symIt);
    JSValue method = JS_UNDEFINED;
    if (atom != JS_ATOM_NULL) {
        method = JS_GetProperty(ctx, v, atom);
        JS_FreeAtom(ctx, atom);
    }
    JS_FreeValue(ctx, symIt);
    if (JS_IsException(method)) {
        JS_FreeValue(ctx, method);
        return JS_EXCEPTION;
    }
    if (!JS_IsFunction(ctx, method)) {
        JS_FreeValue(ctx, method);
        return JS_ThrowTypeError(ctx, "value is not iterable");
    }
    JSValue iter = JS_Call(ctx, method, v, 0, NULL);
    JS_FreeValue(ctx, method);
    return iter;
}

__attribute__((export_name("iter_new")))
int64_t qz_guest_iter_new(int64_t target)
{
    /* 失败哨兵：0x7FF9|0xFFFFFFFF。槽 idx 恒 < g_iterCount ≤ 0xFFFFFFFF，
     * 故 qz_iter_slot 必拒 → iter_pull 直接 done，不会误用槽 0 的迭代器。 */
    const int64_t ITER_FAIL = (int64_t)(((uint64_t)0x7FF9 << 48) | 0xFFFFFFFFu);
    if (!g_current_rt) return ITER_FAIL;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return ITER_FAIL;
    JSValue t = qz_tojs(ctx, target);
    JSValue iter = qz_get_iterator(ctx, t);
    JS_FreeValue(ctx, t);
    if (JS_IsException(iter)) { qz_propagate_throw(ctx); return ITER_FAIL; }
    JSValue next = JS_GetPropertyStr(ctx, iter, "next");
    if (g_iterCount == g_iterCap) {
        uint32_t ncap = g_iterCap ? g_iterCap * 2 : 32;
        QzIter *n = (QzIter *)realloc(g_iters, (size_t)ncap * sizeof(QzIter));
        if (!n) { JS_FreeValue(ctx, iter); JS_FreeValue(ctx, next); return ITER_FAIL; }
        memset(n + g_iterCap, 0, (size_t)(ncap - g_iterCap) * sizeof(QzIter));
        g_iters = n; g_iterCap = ncap;
    }
    uint32_t idx = g_iterCount++;
    g_iters[idx].iter = iter;
    g_iters[idx].next = next;
    g_iters[idx].cur = JS_UNDEFINED;
    g_iters[idx].done = 0;
    return (int64_t)(((uint64_t)0x7FF9 << 48) | (uint64_t)idx);
}

/* iter_pull→i64（BigInt 语义：0 = continue，1 = done）。*/
__attribute__((export_name("iter_pull")))
int64_t qz_guest_iter_pull(int64_t handle)
{
    if (!g_current_rt) return 1;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 1;
    QzIter *it = NULL;
    if (!qz_iter_slot((uint32_t)((uint64_t)handle & 0xFFFFFFFFu), &it) || it->done) return 1;
    JSValue res = JS_Call(ctx, it->next, it->iter, 0, NULL);
    if (JS_IsException(res)) { JS_FreeValue(ctx, res); it->done = 1; qz_propagate_throw(ctx); return 1; }
    JSValue done = JS_GetPropertyStr(ctx, res, "done");
    int isDone = JS_ToBool(ctx, done);
    JS_FreeValue(ctx, done);
    JS_FreeValue(ctx, it->cur);
    it->cur = JS_GetPropertyStr(ctx, res, "value");
    JS_FreeValue(ctx, res);
    if (isDone) { it->done = 1; return 1; }
    return 0;
}

__attribute__((export_name("iter_val")))
int64_t qz_guest_iter_val(int64_t handle)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    QzIter *it = NULL;
    if (!qz_iter_slot((uint32_t)((uint64_t)handle & 0xFFFFFFFFu), &it)) return 0;
    int64_t r = qz_ret(ctx, it->cur);
    return r;
}

__attribute__((export_name("iter_close")))
void qz_guest_iter_close(int64_t handle)
{
    if (!g_current_rt) return;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    uint32_t idx = (uint32_t)((uint64_t)handle & 0xFFFFFFFFu);
    QzIter *it = NULL;
    if (!qz_iter_slot(idx, &it)) return;
    if (!it->done) {
        JSValue ret = JS_GetPropertyStr(ctx, it->iter, "return");
        if (JS_IsFunction(ctx, ret)) {
            JSValue r = JS_Call(ctx, ret, it->iter, 0, NULL);
            if (JS_IsException(r)) qz_propagate_throw(ctx); else JS_FreeValue(ctx, r);
        }
        JS_FreeValue(ctx, ret);
        it->done = 1;
    }
    JS_FreeValue(ctx, it->cur);
    it->cur = JS_UNDEFINED;
}

/* iter_array(v, limit)→i64：可迭代物 → 宿主数组（展开/解构用）。
 * limit < 0 消费全部；limit >= 0 最多取 limit 个元素后按迭代协议调用 return() 关闭。*/
static int64_t qz_guest_iter_array_limited(int64_t v, int32_t limit)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    JSValue t = qz_tojs(ctx, v);
    JSValue out = JS_NewArray(ctx);
    JSValue iter = qz_get_iterator(ctx, t);
    if (JS_IsException(iter)) {
        JS_FreeValue(ctx, t); JS_FreeValue(ctx, out);
        qz_propagate_throw(ctx);
        return (int64_t)((uint64_t)0x7FF9 << 48);
    }
    JSValue next = JS_GetPropertyStr(ctx, iter, "next");
    uint32_t n = 0;
    int done = 0, threw = 0;
    for (;;) {
        if (limit >= 0 && n >= (uint32_t)limit) break;
        JSValue res = JS_Call(ctx, next, iter, 0, NULL);
        if (JS_IsException(res)) { qz_propagate_throw(ctx); threw = 1; break; }
        JSValue donev = JS_GetPropertyStr(ctx, res, "done");
        int isDone = JS_ToBool(ctx, donev);
        JS_FreeValue(ctx, donev);
        if (isDone) { JS_FreeValue(ctx, res); done = 1; break; }
        JSValue val = JS_GetPropertyStr(ctx, res, "value");
        JS_SetPropertyUint32(ctx, out, n++, val);   /* 接管 val */
        JS_FreeValue(ctx, res);
    }
    if (!threw && !done && limit >= 0) {
        JSValue ret = JS_GetPropertyStr(ctx, iter, "return");
        if (JS_IsFunction(ctx, ret)) {
            JSValue rr = JS_Call(ctx, ret, iter, 0, NULL);
            if (JS_IsException(rr)) { threw = 1; qz_propagate_throw(ctx); }
            else JS_FreeValue(ctx, rr);
        }
        JS_FreeValue(ctx, ret);
    }
    JS_FreeValue(ctx, next);
    JS_FreeValue(ctx, iter);
    JS_FreeValue(ctx, t);
    if (threw) { JS_FreeValue(ctx, out); return (int64_t)((uint64_t)0x7FF9 << 48); }
    int64_t r = qz_ret(ctx, out);
    JS_FreeValue(ctx, out);
    return r;
}
__attribute__((export_name("iter_array")))
int64_t qz_guest_iter_array(int64_t v)
{
    return qz_guest_iter_array_limited(v, -1);
}
__attribute__((export_name("iter_array_n")))
int64_t qz_guest_iter_array_n(int64_t v, int32_t limit)
{
    return qz_guest_iter_array_limited(v, limit);
}

/* 按 wasm 数组布局把 n 个原始 tagged 元素追加到 dst 尾部（必要时 malloc 扩容）。
 * 用于 spread_into/push 这类必须保住闭包句柄的场合：经 JS 物化会把闭包变 undefined。*/
static int qz_arr_append_raw(uint32_t dstOff, const int64_t *els, int32_t n)
{
    int32_t len = 0, cap = 0, dataOff = 0;
    memcpy(&len, (const void *)(uintptr_t)dstOff, 4);
    memcpy(&cap, (const void *)(uintptr_t)(dstOff + 4), 4);
    memcpy(&dataOff, (const void *)(uintptr_t)(dstOff + 8), 4);
    if (len + n > cap) {
        int32_t newCap = (len + n) < 4 ? 4 : (len + n) * 2;
        void *nd = malloc((size_t)(uint32_t)newCap * 8);
        if (!nd) return -1;
        if (len > 0) memcpy(nd, (const void *)(uintptr_t)dataOff, (size_t)len * 8);
        dataOff = (int32_t)(uintptr_t)nd;
        cap = newCap;
        memcpy((void *)(uintptr_t)(dstOff + 4), &cap, 4);
        memcpy((void *)(uintptr_t)(dstOff + 8), &dataOff, 4);
    }
    memcpy((void *)(uintptr_t)((uint32_t)dataOff + (uint32_t)len * 8u), els, (size_t)n * 8);
    len += n;
    memcpy((void *)(uintptr_t)dstOff, &len, 4);
    return 0;
}

/* spread_into(dstArr, src)→i64：[...src] 按迭代协议并入数组。*/
__attribute__((export_name("spread_into")))
int64_t qz_guest_spread_into(int64_t dst, int64_t src)
{
    if (!g_current_rt) return dst;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return dst;
    /* wasm 数组 → wasm 数组：逐元素原样追加。经 JS 物化会丢闭包（回调静默变
     * undefined），且 undefined 槽会变成洞。数组的迭代序 = 0..len-1。 */
    if (((uint64_t)dst >> 48) == 0x7FFB && ((uint64_t)src >> 48) == 0x7FFB) {
        int32_t slen = 0, sdata = 0;
        uint32_t soff = (uint32_t)((uint64_t)src & 0xFFFFFFFFu);
        memcpy(&slen, (const void *)(uintptr_t)soff, 4);
        memcpy(&sdata, (const void *)(uintptr_t)(soff + 8), 4);
        if (slen > 0) {
            int64_t *els = malloc((size_t)slen * 8u);
            if (!els) return dst;
            memcpy(els, (const void *)(uintptr_t)sdata, (size_t)slen * 8u);
            const int64_t hole = (int64_t)0x7FF9000000000002ULL;
            for (int32_t i = 0; i < slen; i++)
                if (els[i] == hole) els[i] = QZ_UNDEF_HANDLE;
            if (qz_arr_append_raw((uint32_t)dst, els, slen) != 0) {
                free(els);
                return dst;
            }
            free(els);
        }
        return dst;
    }
    JSValue d = qz_tojs(ctx, dst), s = qz_tojs(ctx, src);
    if (JS_IsObject(d)) {
        JSValue lv = JS_GetPropertyStr(ctx, d, "length");
        double f = 0; JS_ToFloat64(ctx, &f, lv);
        JS_FreeValue(ctx, lv);
        uint32_t n = (uint32_t)f;
        JSValue iter = qz_get_iterator(ctx, s);
        if (JS_IsException(iter)) {
            qz_propagate_throw(ctx);
            JS_FreeValue(ctx, d); JS_FreeValue(ctx, s);
            return dst;
        }
        JSValue next = JS_GetPropertyStr(ctx, iter, "next");
        int threw = 0;
        for (;;) {
            JSValue res = JS_Call(ctx, next, iter, 0, NULL);
            if (JS_IsException(res)) { qz_propagate_throw(ctx); threw = 1; break; }
            JSValue done = JS_GetPropertyStr(ctx, res, "done");
            int isDone = JS_ToBool(ctx, done);
            JS_FreeValue(ctx, done);
            if (isDone) { JS_FreeValue(ctx, res); break; }
            JSValue val = JS_GetPropertyStr(ctx, res, "value");
            JS_SetPropertyUint32(ctx, d, n++, val);
            JS_FreeValue(ctx, res);
        }
        JS_FreeValue(ctx, next);
        JS_FreeValue(ctx, iter);
        if (threw) { JS_FreeValue(ctx, d); JS_FreeValue(ctx, s); return dst; }
    }
    if (((uint64_t)dst >> 48) == 0x7FFB)
        qz_arr_writeback((uint32_t)((uint64_t)dst & 0xFFFFFFFFu), d);
    int64_t r = qz_ret(ctx, d);
    JS_FreeValue(ctx, d); JS_FreeValue(ctx, s);
    return r;
}

/* empty_array()→i64：rest 形参缺省 / 空数组。*/
__attribute__((export_name("empty_array")))
int64_t qz_guest_empty_array(void)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    JSValue a = JS_NewArray(ctx);
    int64_t r = qz_ret(ctx, a);
    JS_FreeValue(ctx, a);
    return r;
}

/* str_chars(s)→i64：字符串 → 码点字符数组（按码点切，非 UTF-16 单元）。*/
__attribute__((export_name("str_chars")))
int64_t qz_guest_str_chars(int64_t v)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    JSValue s = qz_tojs(ctx, v);
    JSValue out = JS_NewArray(ctx);
    if (JS_IsString(s)) {
        size_t len = 0;
        const char *p = JS_ToCStringLen(ctx, &len, s);
        if (p) {
            uint32_t n = 0;
            size_t i = 0;
            while (i < len) {
                unsigned char c = (unsigned char)p[i];
                size_t cl = (c < 0x80) ? 1 : (c < 0xE0) ? 2 : (c < 0xF0) ? 3 : 4;
                if (i + cl > len) cl = len - i;
                JS_SetPropertyUint32(ctx, out, n++, JS_NewStringLen(ctx, p + i, cl));
                i += cl;
            }
            JS_FreeCString(ctx, p);
        }
    }
    int64_t r = qz_ret(ctx, out);
    JS_FreeValue(ctx, s); JS_FreeValue(ctx, out);
    return r;
}

/* regex(strId)→i64：编译期正则字面量 → 宿主 RegExp。*/
__attribute__((export_name("regex")))
int64_t qz_guest_regex(int32_t strId)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    size_t len = 0;
    const char *s = qz_str_by_id(strId, &len);
    if (!s) return 0;
    /* 编译期正则字面量以 `/pattern/flags` 原文进字符串表；RegExp 构造只收 pattern + flags，
     * 直接把整段原文传进去会把首尾斜杠也当模式字符（re.test("abc123") 静默 false）。*/
    const char *pat = s;
    size_t patLen = len;
    const char *flags = "";
    size_t flagsLen = 0;
    if (len >= 2 && s[0] == '/') {
        size_t end = len;
        while (end > 1) {
            char c = s[end - 1];
            if (c == 'd' || c == 'g' || c == 'i' || c == 'm' || c == 's' || c == 'u' || c == 'v' || c == 'y') end--;
            else break;
        }
        if (end > 1 && s[end - 1] == '/') {
            pat = s + 1;
            patLen = end - 2;
            flags = s + end;
            flagsLen = len - end;
        }
    }
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue ctor = JS_GetPropertyStr(ctx, g, "RegExp");
    JSValue re = JS_EXCEPTION;
    if (JS_IsFunction(ctx, ctor)) {
        JSValue args[2] = {
            JS_NewStringLen(ctx, pat, patLen),
            JS_NewStringLen(ctx, flags, flagsLen),
        };
        re = JS_Call(ctx, ctor, g, 2, args);
        JS_FreeValue(ctx, args[0]); JS_FreeValue(ctx, args[1]);
    }
    JS_FreeValue(ctx, ctor); JS_FreeValue(ctx, g);
    int64_t r = qz_ret(ctx, re);
    JS_FreeValue(ctx, re);
    return r;
}

#ifdef QZ_QZJS_GUEST
static JSValue js_guest_log_value(JSContext *ctx, JSValueConst this_val,
                                  int argc, JSValueConst *argv)
{
    for (int i = 0; i < argc; i++) {
        if (i) fputc(' ', stdout);
        size_t len = 0;
        const char *text = JS_ToCStringLen(ctx, &len, argv[i]);
        if (text) {
            fwrite(text, 1, len, stdout);
            JS_FreeCString(ctx, text);
        }
    }
    fputc('\n', stdout);
    return JS_UNDEFINED;
}
#endif

/* log(v)：调试输出到 stderr。*/
__attribute__((export_name("log")))
void qz_guest_log(int64_t v)
{
    if (!g_current_rt) return;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    JSValue s = qz_tojs(ctx, v);
    size_t len = 0;
    const char *p = JS_ToCStringLen(ctx, &len, s);
    if (p) {
#ifdef QZ_QZJS_GUEST
        fwrite(p, 1, len, stdout); fputc('\n', stdout); fflush(stdout);
#else
        fwrite(p, 1, len, stderr); fputc('\n', stderr);
#endif
        JS_FreeCString(ctx, p);
    }
    JS_FreeValue(ctx, s);
}

/* is_symbol_host(v)→i32：宿主值是否 JS symbol。*/
__attribute__((export_name("is_symbol_host")))
int32_t qz_guest_is_symbol_host(int64_t a)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    JSValue v = qz_tojs(ctx, a);
    int32_t r = JS_IsSymbol(v) ? 1 : 0;
    JS_FreeValue(ctx, v);
    return r;
}

/* err_stack(e)→i64：Error 实例的 .stack 字符串（缺失即 undefined）。*/
__attribute__((export_name("err_stack")))
int64_t qz_guest_err_stack(int64_t v)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    JSValue e = qz_tojs(ctx, v);
    JSValue st = JS_GetPropertyStr(ctx, e, "stack");
    int64_t r = qz_ret(ctx, st);
    JS_FreeValue(ctx, e); JS_FreeValue(ctx, st);
    return r;
}

/* object_rest(src, excl0..excl7)→i64：{...rest}——去掉已绑定键；-1 为空槽。*/
__attribute__((export_name("object_rest")))
int64_t qz_guest_object_rest(int64_t src, int32_t e0, int32_t e1, int32_t e2,
                             int32_t e3, int32_t e4, int32_t e5, int32_t e6, int32_t e7)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    JSValue s = qz_tojs(ctx, src);
    JSValue out = JS_NewObject(ctx);
    int32_t excl[8] = { e0, e1, e2, e3, e4, e5, e6, e7 };
    JSPropertyEnum *tab = NULL;
    uint32_t n = 0;
    if (JS_IsObject(s) &&
        JS_GetOwnPropertyNames(ctx, &tab, &n, s,
            JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_ENUM_ONLY) == 0) {
        for (uint32_t i = 0; i < n; i++) {
            JSValue kv = JS_AtomToValue(ctx, tab[i].atom);
            int is_sym = JS_IsSymbol(kv);
            JS_FreeValue(ctx, kv);
            const char *k = is_sym ? NULL : JS_AtomToCString(ctx, tab[i].atom);
            int skip = 0;
            if (k) {
                for (int32_t e = 0; e < 8; e++) {
                    if (excl[e] < 0) continue;
                    size_t el = 0;
                    const char *es = qz_str_by_id(excl[e], &el);
                    if (es && el == strlen(k) && memcmp(es, k, el) == 0) { skip = 1; break; }
                }
                JS_FreeCString(ctx, k);
            }
            if (!skip) {
                JSValue v = JS_GetProperty(ctx, s, tab[i].atom);
                JS_SetProperty(ctx, out, tab[i].atom, v);
            }
            JS_FreeAtom(ctx, tab[i].atom);
        }
        js_free(ctx, tab);
    }
    int64_t r = qz_ret(ctx, out);
    JS_FreeValue(ctx, s); JS_FreeValue(ctx, out);
    return r;
}

/* prot_check(v, op)：写保护检查（freeze/seal 后写应失败）。
 * AOT 侧用它在写入点提前 trap；这里把不可写属性检出为异常。*/
__attribute__((export_name("prot_check")))
void qz_guest_prot_check(int64_t v, int32_t nameId)
{
    (void)nameId;   /* 第二参实为属性名 strId（对齐宿主 protGuard），非 op */
    if (!g_current_rt) return;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return;
    /* 冻结/不可扩展 → 写失败。op 语义不在参数里：产物只在写点调用本函数。*/
    /* in-module POJO/实例：标志存块内（qz_tojs 每次新建对象，看不到它）。*/
    {
        uint32_t off = 0;
        if (qz_mem_block_of(v, &off)) {
            size_t nlen = 0;
            const char *nm = qz_str_by_id(nameId, &nlen);
            if (nm) { qz_mem_check_write(ctx, v, off, nm, nlen); }
            else if (qz_pojo_flags(off)) qz_set_throw(ctx, JS_NewTypeError(ctx, "cannot assign to non-extensible object"));
            return;
        }
    }
    /* 类值不可冻结：Object.freeze(C) 已在 builtin 里 loud，写保护状态无从记录，
     * 这里无事可查——物化类值只会拿 clsId 当内存基址读垃圾。*/
    if (qz_clsvalue_of(v) >= 0) return;
    JSValue o = qz_tojs(ctx, v);
    int sealed_ = JS_IsObject(o) ? !JS_IsExtensible(ctx, o) : 0;
    JS_FreeValue(ctx, o);
    if (sealed_) qz_set_throw(ctx, JS_NewTypeError(ctx, "cannot assign to non-extensible object"));
}

/* obj_assign(id, dst, a0, a1, a2)：Object.assign(dst, ...srcs)（最多 3 源）。*/
__attribute__((export_name("obj_assign")))
int64_t qz_guest_obj_assign(int32_t id, int64_t dst, int64_t a0, int64_t a1, int64_t a2)
{
    (void)id;
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    { int32_t dcls0 = qz_clsvalue_of(dst);
      if (dcls0 >= 0 || qz_clsvalue_of(a0) >= 0 || qz_clsvalue_of(a1) >= 0 || qz_clsvalue_of(a2) >= 0) {
          int64_t srcs0[3] = { a0, a1, a2 };
          for (int si = 0; si < 3; si++) {
              int32_t scls = qz_clsvalue_of(srcs0[si]);
              if (scls >= 0) { qz_class_assign_into(ctx, dst, scls); continue; }
              if (dcls0 < 0) continue;
              JSValue sv = qz_tojs(ctx, srcs0[si]);
              if (JS_IsNull(sv) || JS_IsUndefined(sv) || !JS_IsObject(sv)) { JS_FreeValue(ctx, sv); continue; }
              JSPropertyEnum *tab = NULL; uint32_t pn = 0;
              if (JS_GetOwnPropertyNames(ctx, &tab, &pn, sv,
                      JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_ENUM_ONLY) == 0) {
                  for (uint32_t pi = 0; pi < pn; pi++) {
                      JSValue kv = JS_AtomToValue(ctx, tab[pi].atom);
                      int32_t sid = qz_class_key_sid(ctx, dcls0, kv);
                      if (sid != -1) {
                          JSValue pv = JS_GetProperty(ctx, sv, tab[pi].atom);
                          int64_t raw = qz_ret(ctx, pv);
                          qz_class_set_static_impl(ctx, dcls0, sid, raw, 1);
                          JS_FreeValue(ctx, pv);
                      }
                      JS_FreeValue(ctx, kv);
                      JS_FreeAtom(ctx, tab[pi].atom);
                  }
                  js_free(ctx, tab);
              }
              JS_FreeValue(ctx, sv);
          }
          return dst;
      } }
    JSValue d = qz_tojs(ctx, dst);
    int64_t srcs[3] = { a0, a1, a2 };
    JSValue undef = JS_UNDEFINED;
    for (int i = 0; i < 3; i++) {
        JSValue s = qz_tojs(ctx, srcs[i]);
        /* undefined/null 源按 JS 语义跳过 */
        if (!JS_IsUndefined(s) && !JS_IsNull(s) && JS_IsObject(s)) {
            JSPropertyEnum *tab = NULL;
            uint32_t n = 0;
            if (JS_GetOwnPropertyNames(ctx, &tab, &n, s, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
                for (uint32_t k = 0; k < n; k++) {
                    JSValue v = JS_GetProperty(ctx, s, tab[k].atom);
                    JS_SetProperty(ctx, d, tab[k].atom, v);
                    JS_FreeAtom(ctx, tab[k].atom);
                }
                js_free(ctx, tab);
            }
        }
        JS_FreeValue(ctx, s);
    }
    (void)undef;
    int64_t r = qz_ret(ctx, d);
    JS_FreeValue(ctx, d);
    return r;
}

/* tagged_strings(cookedId, rawId)→i64：用户标签模板 strings 对象（含 .raw）。*/
__attribute__((export_name("tagged_strings")))
int64_t qz_guest_tagged_strings(int64_t cooked, int64_t raw)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    JSValue c = qz_tojs(ctx, cooked), r0 = qz_tojs(ctx, raw);
    JSValue out = JS_NewArray(ctx);
    if (JS_IsArray(c)) {
        JSValue lv = JS_GetPropertyStr(ctx, c, "length");
        double f = 0; JS_ToFloat64(ctx, &f, lv);
        JS_FreeValue(ctx, lv);
        uint32_t n = (uint32_t)f;
        for (uint32_t i = 0; i < n; i++)
            JS_SetPropertyUint32(ctx, out, i, JS_GetPropertyUint32(ctx, c, i));
        /* strings.raw：不可枚举但可读，按 ECMA-262 定义 */
        JS_DefinePropertyValueStr(ctx, out, "raw", JS_DupValue(ctx, r0),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    }
    int64_t r = qz_ret(ctx, out);
    JS_FreeValue(ctx, c); JS_FreeValue(ctx, r0); JS_FreeValue(ctx, out);
    return r;
}

/* bigint_lit(strId)→i64：BigInt 字面量（十进制串）→ 值。*/
__attribute__((export_name("bigint_lit")))
int64_t qz_guest_bigint_lit(int32_t strId)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    size_t len = 0;
    const char *s = qz_str_by_id(strId, &len);
    if (!s) return 0;
    JSValue b = JS_NewBigInt64(ctx, 0);
    /* 走字符串→BigInt 的通用路径，避免自行解析超 64 位 */
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue fn = JS_GetPropertyStr(ctx, g, "BigInt");
    if (JS_IsFunction(ctx, fn)) {
        JSValue arg = JS_NewStringLen(ctx, s, len);
        JSValue r0 = JS_Call(ctx, fn, g, 1, &arg);
        JS_FreeValue(ctx, arg);
        if (!JS_IsException(r0)) { JS_FreeValue(ctx, b); b = r0; }
        else JS_FreeValue(ctx, r0);
    }
    JS_FreeValue(ctx, fn); JS_FreeValue(ctx, g);
    int64_t r = qz_ret(ctx, b);
    JS_FreeValue(ctx, b);
    return r;
}

/* str_method(recv, mid, a0, a1)→i64：字符串方法回退（按名调用）。*/
__attribute__((export_name("str_method")))
int64_t qz_guest_str_method(int64_t recv, int32_t mid, int64_t a0, int64_t a1)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    size_t nlen = 0;
    const char *name = qz_str_by_id(mid, &nlen);
    if (!name) return 0;
    char nm[64];
    if (nlen >= sizeof(nm)) return 0;
    memcpy(nm, name, nlen); nm[nlen] = '\0';
    JSValue r0 = qz_tojs(ctx, recv);
    JSValue fn = JS_GetPropertyStr(ctx, r0, nm);
    int64_t r = 0;
    if (JS_IsFunction(ctx, fn)) {
        JSValue argv[2];
        int argc = 0;
        JSValue p0 = qz_tojs(ctx, a0);
        if (!JS_IsUndefined(p0)) argv[argc++] = p0;
        else JS_FreeValue(ctx, p0);
        JSValue p1 = qz_tojs(ctx, a1);
        if (!JS_IsUndefined(p1)) argv[argc++] = p1;
        else JS_FreeValue(ctx, p1);
        JSValue res = JS_Call(ctx, fn, r0, argc, argv);
        for (int i = 0; i < argc; i++) JS_FreeValue(ctx, argv[i]);
        if (!JS_IsException(res)) { r = qz_ret(ctx, res); JS_FreeValue(ctx, res); }
        else JS_FreeValue(ctx, res);
    }
    JS_FreeValue(ctx, fn); JS_FreeValue(ctx, r0);
    return r;
}

/* ── M6b: method_call（recv, mid, a0..a3, ovf）→ i64 ───────────────
 * 纯宿主可达的部分：字符串 / 数组 / BigInt / 布尔 / 函数三件套 / POJO 与宿主对象
 * 方法（走 QuickJS 属性查找）。类实例方法需回调 wasm 导出，本层不处理（返回 undefined）。*/

/* 收集实参：a0..a3 中「已给」的槽 + ovf 数组（其 [0] 是实参 3，已含于 a3）。*/
static int qz_collect_args(JSContext *ctx, JSValue *out, int cap,
                           JSValue a0, JSValue a1, JSValue a2, JSValue a3, JSValue ovf,
                           int argc)
{
    int n = 0;
    JSValue slots[4] = { a0, a1, a2, a3 };
    int given[4];
    /* argc = 实参个数（≤4，0 = 旧约定）：显式 undefined/null 也算已传。 */
    for (int i = 0; i < 4; i++) given[i] = argc >= 0 ? (i < argc) : !JS_IsUndefined(slots[i]);
    for (int i = 0; i < 4 && n < cap; i++)
        if (given[i]) out[n++] = slots[i];
    if (!JS_IsUndefined(ovf) && JS_IsArray(ovf)) {
        JSValue lv = JS_GetPropertyStr(ctx, ovf, "length");
        double f = 0; JS_ToFloat64(ctx, &f, lv);
        JS_FreeValue(ctx, lv);
        uint32_t len = (uint32_t)f;
        /* ovf[0] 是实参 3：a3 已收则从 1 开始，否则从 0 开始（emitter 约定）*/
        for (uint32_t i = given[3] ? 1 : 0; i < len && n < cap; i++)
            out[n++] = JS_GetPropertyUint32(ctx, ovf, i);
    }
    return n;
}
/* 前向：类方法蹦床类型，定义于下方 closure 节。*/
typedef int64_t (*qz_cls_fn)(int64_t, int64_t, int64_t, int64_t, int64_t);

/* classMeta 表基址（宿主经 __set_clsmeta 注入）。表格式见 qz_clsmeta 注释。*/
static uint32_t g_clsmeta_base = 0;
/* classMeta 项格式（与 emitter 序列化对齐，见 test/m6b-poc/clsmeta_ser.mjs）：
 *   [clsId:i32][parent:i32(-1)][nameStrId:i32][ctorSlot:i32(-1)]
 *   [nMethods:i32][nStatics:i32][nAccessors:i32][nStaticAccessors:i32]
 *   methods        × nMethods        : [nameStrId:i32][slot:i32][n:i32][rest:i8][pad:3]
 *   statics        × nStatics        : [nameStrId:i32][slot:i32][n:i32]
 *   accessors      × nAccessors      : [nameStrId:i32][getSlot:i32][setSlot:i32]
 *   staticAccessors× nStaticAccessors: [nameStrId:i32][getSlot:i32][setSlot:i32]
 * 项按 clsId 顺序紧密排列；索引表 = [count:i32][clsId0_itemOff:i32]×count，随后是项数据。
 * 静态访问器入表是后加的：类值（工厂类表达式）的 `C.gs` 只能按 clsId 反查表，
 * 早期只有序列化实例访问器，静态侧无从解析。*/
#define QZ_CLSMETA_HDR 52   /* +[nameStrId:i32]@40 [ctorLen:i32]@44 [nStaticOrder:i32]@48; staticOrder ids follow staticFields */

static void qz_class_state_reset(void);
/* __set_clsmeta(base:i32)：宿主注入 classMeta 表。每次换程序重新注入 → 清空上一程序
 * 的类静态值/墓碑/冻结标志/动态类克隆（clsId 与 nameStrId 都是按程序重新编号的）。*/
__attribute__((export_name("__set_clsmeta")))
void qz_guest_set_clsmeta(int32_t base)
{
    qz_class_state_reset();
    qz_class_proto_reset();
    qz_cls_inst_fn_reset();
    g_clsmeta_base = (uint32_t)base;
}

/* 按 clsId 取 classMeta 项偏移（字节）。无表或 clsId 越界 → 0。*/
/* 动态类（类表达式工厂：每次求值一个新类）的旁路项表。动态 clsId 从静态
 * count 起递增；项由本层 malloc 克隆，不动宿主注入的原表。*/
#define QZ_DYNCLS_CAP 64
static struct { int32_t clsId; uint32_t off; int32_t nbytes; } g_dyncls[QZ_DYNCLS_CAP];
static int32_t g_dyncls_n = 0;
static int32_t g_dyncls_next = -1;

static uint32_t qz_clsmeta_item_off(int32_t clsId)
{
    for (int32_t i = 0; i < g_dyncls_n; i++)
        if (g_dyncls[i].clsId == clsId) return g_dyncls[i].off;
    if (!g_clsmeta_base) return 0;
    const unsigned char *base = (const unsigned char *)(uintptr_t)g_clsmeta_base;
    int32_t count; memcpy(&count, base, 4);
    if (clsId < 0 || clsId >= count) return 0;
    uint32_t off;
    memcpy(&off, base + 4 + (uint32_t)clsId * 4, 4);
    return off;
}

/* 动态类值判定（前向声明在 take_err 旁）：低 32 位是动态克隆 clsId。
 * 静态类值（clsId < count）的成员访问由 emitter 静态发射，不能一律 loud；
 * 这里只拦动态克隆——它们的 clsId 从静态 count 起递增。实例 offset 来自
 * calloc（≥ __heap_base ≈698KB）或 emitter arena（≥12MiB），不会落进 id 值域。*/
static int32_t qz_dyncls_cls(uint32_t low)
{
    for (int32_t i = 0; i < g_dyncls_n; i++)
        if ((uint32_t)g_dyncls[i].clsId == low) return g_dyncls[i].clsId;
    return -1;
}

/* 动态类值上「本层无法表达」的成员操作（低 32 位是 clsId 不是实例 offset，实例
 * 路径会读垃圾并静默返回错值）→ 统一的 loud 出口。静态方法/getter/setter/字段
 * 已支持（按 clsId 查 classMeta + g_statics），剩下的形状走这里。*/
static void qz_dyncls_loud(JSContext *ctx, const char *what)
{
    qz_set_throw(ctx, JS_NewTypeError(ctx,
        "in-module 档暂不支持动态类值（工厂类表达式）的成员访问：%s；"
        "请改为通过静态可见的类名访问，或在独立档（JS 宿主）运行", what));
}

/* 类值判定：tag 0x7FFE 且低 32 位能解析出 classMeta 项（动态旁路表或静态注入表）。
 * 实例的 low 是内存 offset，既不在旁路表也越出静态 count，不会误判。*/
static int32_t qz_clsvalue_of(int64_t v)
{
    if ((uint16_t)((uint64_t)v >> 48) != 0x7FFE) return -1;
    uint32_t low = (uint32_t)((uint64_t)v & 0xFFFFFFFFu);
    if (qz_dyncls_cls(low) >= 0) return (int32_t)low;
    return qz_clsmeta_item_off((int32_t)low) ? (int32_t)low : -1;
}

/* 类值走「接收者当普通对象」的原语（in/转字符串/反射）会 qz_tojs 物化 → 把 clsId
 * 当内存基址读垃圾并静默返回错值 → 一律 loud。静态成员（方法/访问器/字段）本身
 * 是支持的，所以这里不建议改写法，只指出未实现的反射面。*/
static void qz_clsval_loud(JSContext *ctx, const char *what)
{
    qz_set_throw(ctx, JS_NewTypeError(ctx,
        "in-module 档不支持对类值做%s（低 32 位是 clsId，物化成普通对象会读垃圾）；"
        "静态方法/访问器/字段的读写已支持", what));
}

/* 类值自有属性唯一事实源：静态字段/方法/访问器/固有属性/运行期定义全部落在这里。
 * kind: 0 = 已删除墓碑，1 = 数据，2 = 访问器；intrinsic: 1/2/3 = length/name/prototype。 */
#define QZ_CLSPROP_CAP 512
typedef struct {
    int32_t clsId, sid;
    uint8_t kind, w, e, c, gm, sm, intrinsic;
    int32_t mslot;
    int64_t raw, getRef, setRef;
} qz_clsprop_t;
static qz_clsprop_t g_clsprops[QZ_CLSPROP_CAP];
static int32_t g_clsprops_n = 0;

#define QZ_CLSSTATE_CAP 128
typedef struct {
    int32_t clsId;
    uint8_t loaded, ready, frozen, sealed, nonext;
} qz_clsstate_t;
static qz_clsstate_t g_clsstates[QZ_CLSSTATE_CAP];
static int32_t g_clsstates_n = 0;

static int32_t qz_clsprop_find(int32_t clsId, int32_t sid)
{
    for (int32_t i = 0; i < g_clsprops_n; i++)
        if (g_clsprops[i].clsId == clsId && g_clsprops[i].sid == sid) return i;
    return -1;
}
static qz_clsprop_t *qz_clsprop_add(int32_t clsId, int32_t sid)
{
    int32_t k = qz_clsprop_find(clsId, sid);
    if (k >= 0) return &g_clsprops[k];
    if (g_clsprops_n >= QZ_CLSPROP_CAP) return NULL;
    qz_clsprop_t *p = &g_clsprops[g_clsprops_n++];
    memset(p, 0, sizeof(*p));
    p->clsId = clsId; p->sid = sid; p->kind = 1;
    p->w = p->e = p->c = 1;
    return p;
}
static qz_clsstate_t *qz_clsstate_of(int32_t clsId)
{
    for (int32_t i = 0; i < g_clsstates_n; i++)
        if (g_clsstates[i].clsId == clsId) return &g_clsstates[i];
    if (g_clsstates_n >= QZ_CLSSTATE_CAP) return NULL;
    qz_clsstate_t *s = &g_clsstates[g_clsstates_n++];
    memset(s, 0, sizeof(*s));
    s->clsId = clsId;
    return s;
}
static int32_t qz_clsprop_norm_sid(int32_t sid);
static int qz_static_is_deleted(int32_t clsId, int32_t nameId)
{
    int32_t k = qz_clsprop_find(clsId, qz_clsprop_norm_sid(nameId));
    return k >= 0 && g_clsprops[k].kind == 0;
}
static int qz_clsflag_get(int32_t clsId, int which)
{
    qz_clsstate_t *s = qz_clsstate_of(clsId);
    if (!s) return 0;
    return which == 0 ? s->frozen : (which == 1 ? s->sealed : s->nonext);
}
static void qz_clsflag_set(int32_t clsId, int which, int v)
{
    qz_clsstate_t *s = qz_clsstate_of(clsId);
    if (!s) return;
    if (which == 0) s->frozen = (uint8_t)!!v;
    else if (which == 1) s->sealed = (uint8_t)!!v;
    else s->nonext = (uint8_t)!!v;
}

/* 克隆一个类项为新动态类：新 clsId 的 parent 指向原类（语义 = 派生），返回新 clsId。
 * 方法/静态/访问器项按字节复制，故表槽（蹦床）共享——这正是工厂语义所需。*/
static int32_t qz_clsmeta_clone(int32_t srcClsId)
{
    uint32_t srcOff = qz_clsmeta_item_off(srcClsId);
    if (!srcOff) return -1;
    if (g_dyncls_n >= QZ_DYNCLS_CAP) return -1;
    const unsigned char *p = (const unsigned char *)(uintptr_t)srcOff;
    int32_t nMethods, nStatics, nAccessors, nStaticAcc;
    memcpy(&nMethods, p + 16, 4); memcpy(&nStatics, p + 20, 4); memcpy(&nAccessors, p + 24, 4);
    memcpy(&nStaticAcc, p + 28, 4);
    int32_t nStaticFields, nStaticOrder;
    memcpy(&nStaticFields, p + 32, 4); memcpy(&nStaticOrder, p + 48, 4);
    int32_t nbytes = QZ_CLSMETA_HDR + nMethods * 16 + nStatics * 12
        + nAccessors * 12 + nStaticAcc * 12 + nStaticFields * 4 + nStaticOrder * 4;
    unsigned char *dst = (unsigned char *)malloc((size_t)nbytes);
    if (!dst) return -1;
    memcpy(dst, p, (size_t)nbytes);
    if (g_dyncls_next < 0) {
        int32_t count = 0;
        if (g_clsmeta_base) memcpy(&count, (const unsigned char *)(uintptr_t)g_clsmeta_base, 4);
        g_dyncls_next = count > 0 ? count : 0;
    }
    int32_t newId = g_dyncls_next++;
    memcpy(dst, &newId, 4);                    /* [0] = 新 clsId */
    memcpy(dst + 4, &srcClsId, 4);             /* parent = 原类 */
    g_dyncls[g_dyncls_n].clsId = newId;
    g_dyncls[g_dyncls_n].off = (uint32_t)(uintptr_t)dst;
    g_dyncls[g_dyncls_n].nbytes = nbytes;
    g_dyncls_n++;
    return newId;
}

/* 动态类计算属性名方法：创建点把运行期字符串名注册为「clone 自有合成方法」
 * 的别名（classMeta 静态表不可增长，别名单独存字节串，按调用点 strId 文本匹配）。*/
#define QZ_DYNMETH_CAP 128
typedef struct {
    int32_t clsId, slot, n;
    int8_t rest, isStatic;
    char *name;
    size_t nlen;
} qz_dynmeth_t;
static qz_dynmeth_t g_dynmeths[QZ_DYNMETH_CAP];
static int32_t g_dynmeths_n = 0;
static int qz_dynmeth_name_eq(const qz_dynmeth_t *d, int32_t nameStrId)
{
    size_t l = 0;
    const char *s = qz_str_by_id(nameStrId, &l);
    return s && l == d->nlen && memcmp(s, d->name, d->nlen) == 0;
}
static int32_t qz_dynmeth_find(int32_t clsId, int32_t nameStrId, int isStatic, int32_t *n_out, int8_t *rest_out)
{
    for (int32_t i = 0; i < g_dynmeths_n; i++) {
        qz_dynmeth_t *d = &g_dynmeths[i];
        if (d->clsId == clsId && d->isStatic == isStatic && qz_dynmeth_name_eq(d, nameStrId)) {
            if (n_out) *n_out = d->n;
            if (rest_out) *rest_out = d->rest;
            return d->slot;
        }
    }
    return 0;
}

/* 在 classMeta 项里按方法名找表槽。返回 0=未找到，>0=表槽。*/
static int32_t qz_clsmeta_method_slot(int32_t clsId, int32_t nameStrId, int32_t *n_out)
{
    uint32_t off = qz_clsmeta_item_off(clsId);
    if (!off) return 0;
    { int32_t aslot = qz_dynmeth_find(clsId, nameStrId, 0, n_out, NULL); if (aslot) return aslot; }
    const unsigned char *p = (const unsigned char *)(uintptr_t)off;
    int32_t cid, parent, nameId, ctorSlot, nMethods, nStatics, nAccessors;
    memcpy(&cid, p, 4); memcpy(&parent, p+4, 4); memcpy(&nameId, p+8, 4);
    memcpy(&ctorSlot, p+12, 4); memcpy(&nMethods, p+16, 4);
    memcpy(&nStatics, p+20, 4); memcpy(&nAccessors, p+24, 4);
    const unsigned char *q = p + QZ_CLSMETA_HDR;
    for (int32_t i = 0; i < nMethods; i++) {
        int32_t nid, slot, n; int8_t rest;
        memcpy(&nid, q, 4); memcpy(&slot, q+4, 4); memcpy(&n, q+8, 4); memcpy(&rest, q+12, 1);
        if (nid == nameStrId) { if (n_out) *n_out = n; return slot; }
        q += 16;
    }
    return 0;
}

/* 在 classMeta 项里按名字找 getter 槽（getSlot 在 accessors 段）。*/
static int32_t qz_clsmeta_accessor_slot(int32_t clsId, int32_t nameStrId, int wantSet)
{
    uint32_t off = qz_clsmeta_item_off(clsId);
    if (!off) return 0;
    const unsigned char *p = (const unsigned char *)(uintptr_t)off;
    int32_t nMethods, nStatics, nAccessors;
    memcpy(&nMethods, p + 16, 4); memcpy(&nStatics, p + 20, 4); memcpy(&nAccessors, p + 24, 4);
    const unsigned char *q = p + QZ_CLSMETA_HDR + nMethods * 16 + nStatics * 12;
    for (int32_t i = 0; i < nAccessors; i++) {
        int32_t nid, g, st;
        memcpy(&nid, q, 4); memcpy(&g, q+4, 4); memcpy(&st, q+8, 4);
        if (nid == nameStrId) return wantSet ? st : g;
        q += 12;
    }
    return 0;
}

/* 沿继承链找 getter/setter 槽（-1 表示缺该方向）。found=0 表示整条链都没有。*/
static int32_t qz_clsmeta_accessor_chain(int32_t clsId, int32_t nameStrId, int wantSet, int32_t *found)
{
    int32_t cur = clsId, guard = 0;
    if (found) *found = 0;
    while (cur >= 0 && guard++ < 64) {
        int32_t slot = qz_clsmeta_accessor_slot(cur, nameStrId, wantSet);
        uint32_t off = qz_clsmeta_item_off(cur);
        if (!off) break;
        /* 命中的方向也可能是 -1（只有 getter 无 setter）→ 需区分「有项无槽」与「无项」 */
        const unsigned char *p = (const unsigned char *)(uintptr_t)off;
        int32_t nMethods, nStatics, nAccessors;
        memcpy(&nMethods, p + 16, 4); memcpy(&nStatics, p + 20, 4); memcpy(&nAccessors, p + 24, 4);
        const unsigned char *q = p + QZ_CLSMETA_HDR + nMethods * 16 + nStatics * 12;
        for (int32_t i = 0; i < nAccessors; i++) {
            int32_t nid; memcpy(&nid, q, 4);
            if (nid == nameStrId) { if (found) *found = 1; return slot; }
            q += 12;
        }
        int32_t parent; memcpy(&parent, p + 4, 4);
        cur = parent;
    }
    return -1;
}

/* 沿继承链找方法槽（含父类）。*/
static int32_t qz_clsmeta_method_chain(int32_t clsId, int32_t nameStrId, int32_t *n_out, int32_t *foundCls)
{
    int32_t cur = clsId, guard = 0;
    while (cur >= 0 && guard++ < 64) {
        int32_t slot = qz_clsmeta_method_slot(cur, nameStrId, n_out);
        if (slot) { if (foundCls) *foundCls = cur; return slot; }
        uint32_t off = qz_clsmeta_item_off(cur);
        if (!off) break;
        int32_t parent; memcpy(&parent, (const unsigned char *)(uintptr_t)off + 4, 4);
        cur = parent;
    }
    return 0;
}

/* 沿继承链找方法槽 + n + rest（供 method_call 动态打包 rest 形参）。 */
static int32_t qz_clsmeta_method_info(int32_t clsId, int32_t nameStrId, int32_t *n_out, int32_t *rest_out)
{
    int32_t cur = clsId, guard = 0;
    while (cur >= 0 && guard++ < 64) {
        uint32_t off = qz_clsmeta_item_off(cur);
        if (!off) break;
        { int32_t aslot = qz_dynmeth_find(cur, nameStrId, 0, n_out, rest_out); if (aslot) return aslot; }
        const unsigned char *p = (const unsigned char *)(uintptr_t)off;
        int32_t nMethods; memcpy(&nMethods, p + 16, 4);
        const unsigned char *q = p + QZ_CLSMETA_HDR;
        for (int32_t i = 0; i < nMethods; i++) {
            int32_t nid, slot, n; int8_t rest;
            memcpy(&nid, q, 4); memcpy(&slot, q+4, 4); memcpy(&n, q+8, 4); memcpy(&rest, q+12, 1);
            if (nid == nameStrId) { if (n_out) *n_out = n; if (rest_out) *rest_out = rest; return slot; }
            q += 16;
        }
        int32_t parent; memcpy(&parent, p + 4, 4); cur = parent;
    }
    return 0;
}

/* 在 classMeta 项的 statics 段按名字找静态方法槽。*/
static int32_t qz_clsmeta_static_slot(int32_t clsId, int32_t nameStrId, int32_t *n_out)
{
    uint32_t off = qz_clsmeta_item_off(clsId);
    if (!off) return 0;
    { int32_t aslot = qz_dynmeth_find(clsId, nameStrId, 1, n_out, NULL); if (aslot) return aslot; }
    const unsigned char *p = (const unsigned char *)(uintptr_t)off;
    int32_t nMethods, nStatics;
    memcpy(&nMethods, p + 16, 4); memcpy(&nStatics, p + 20, 4);
    const unsigned char *q = p + QZ_CLSMETA_HDR + nMethods * 16;
    for (int32_t i = 0; i < nStatics; i++) {
        int32_t nid, slot, n;
        memcpy(&nid, q, 4); memcpy(&slot, q+4, 4); memcpy(&n, q+8, 4);
        if (nid == nameStrId) { if (n_out) *n_out = n; return slot; }
        q += 12;
    }
    return 0;
}

/* 沿继承链找静态方法槽（JS：派生类静态查找含父类 static）。*/
static int32_t qz_clsmeta_static_chain(int32_t clsId, int32_t nameStrId, int32_t *n_out)
{
    int32_t cur = clsId, guard = 0;
    while (cur >= 0 && guard++ < 64) {
        if (!qz_static_is_deleted(cur, nameStrId)) {
            int32_t slot = qz_clsmeta_static_slot(cur, nameStrId, n_out);
            if (slot) return slot;
        }
        uint32_t off = qz_clsmeta_item_off(cur);
        if (!off) break;
        int32_t parent; memcpy(&parent, (const unsigned char *)(uintptr_t)off + 4, 4);
        cur = parent;
    }
    return 0;
}

/* 在某项的 staticAccessors 段按名字找 get/set 槽。返回 -2 = 该类无此项。*/
static int32_t qz_clsmeta_static_accessor_slot(int32_t clsId, int32_t nameStrId, int wantSet)
{
    uint32_t off = qz_clsmeta_item_off(clsId);
    if (!off) return -2;
    const unsigned char *p = (const unsigned char *)(uintptr_t)off;
    int32_t nMethods, nStatics, nAccessors, nStaticAcc;
    memcpy(&nMethods, p + 16, 4); memcpy(&nStatics, p + 20, 4);
    memcpy(&nAccessors, p + 24, 4); memcpy(&nStaticAcc, p + 28, 4);
    const unsigned char *q = p + QZ_CLSMETA_HDR + nMethods * 16 + nStatics * 12 + nAccessors * 12;
    for (int32_t i = 0; i < nStaticAcc; i++) {
        int32_t nid, g, st;
        memcpy(&nid, q, 4); memcpy(&g, q+4, 4); memcpy(&st, q+8, 4);
        if (nid == nameStrId) return wantSet ? st : g;
        q += 12;
    }
    return -2;
}

/* 沿继承链找静态访问器槽。found=0 表示整条链都没有该访问器。
 * 与 qz_clsmeta_accessor_chain 同形：-1 = 命中但本方向缺失（只有 setter/getter）。*/
static int32_t qz_clsmeta_static_accessor_chain(int32_t clsId, int32_t nameStrId,
                                               int wantSet, int32_t *found)
{
    int32_t cur = clsId, guard = 0;
    if (found) *found = 0;
    while (cur >= 0 && guard++ < 64) {
        if (!qz_static_is_deleted(cur, nameStrId)) {
            int32_t slot = qz_clsmeta_static_accessor_slot(cur, nameStrId, wantSet);
            if (slot != -2) { if (found) *found = 1; return slot; }
        }
        uint32_t off = qz_clsmeta_item_off(cur);
        if (!off) break;
        int32_t parent; memcpy(&parent, (const unsigned char *)(uintptr_t)off + 4, 4);
        cur = parent;
    }
    return -1;
}

/* 沿继承链找静态**字段名**（declared，与是否已 lazy 初始化无关）。
 * fields 段排在 staticAccessors 之后：[nameStrId:i32] × nStaticFields。*/
static int32_t qz_clsmeta_static_field_chain(int32_t clsId, int32_t nameStrId)
{
    int32_t cur = clsId, guard = 0;
    while (cur >= 0 && guard++ < 64) {
        uint32_t off = qz_clsmeta_item_off(cur);
        if (!off) break;
        if (qz_static_is_deleted(cur, nameStrId)) {
            int32_t parent; memcpy(&parent, (const unsigned char *)(uintptr_t)(off + 4), 4);
            cur = parent;
            continue;
        }
        const unsigned char *p = (const unsigned char *)(uintptr_t)off;
        int32_t nMethods, nStatics, nAccessors, nStaticAcc, nStaticFields;
        memcpy(&nMethods, p + 16, 4); memcpy(&nStatics, p + 20, 4);
        memcpy(&nAccessors, p + 24, 4); memcpy(&nStaticAcc, p + 28, 4);
        memcpy(&nStaticFields, p + 32, 4);
        const unsigned char *q = p + QZ_CLSMETA_HDR + nMethods * 16 + nStatics * 12
                                  + nAccessors * 12 + nStaticAcc * 12;
        for (int32_t i = 0; i < nStaticFields; i++) {
            int32_t nid; memcpy(&nid, q + i * 4, 4);
            if (nid == nameStrId) return 1;
        }
        int32_t parent; memcpy(&parent, p + 4, 4);
        cur = parent;
    }
    return 0;
}
/* 动态类方法 >4 形参：C 侧只能通过 5 参蹦床调用，溢出段经此全局暂存，
 * 由该方法的蹦床在入口读取并清空（与 __args 同款单向通道）。*/
static int64_t g_method_ovf = 0;
__attribute__((export_name("method_ovf_get")))
int64_t qz_guest_method_ovf_get(void)
{
    int64_t v = g_method_ovf;
    g_method_ovf = 0;
    return v;
}
/* C 侧回调/展开调用暂存的全量实参数组：产物方法入口在 __args 未写时经
 * qz.args_take 取走（消费即清；与 __args 同款单向通道）。*/
static int64_t g_method_args = 0;
__attribute__((export_name("args_take")))
int64_t qz_guest_args_take(void)
{
    int64_t v = g_method_args;
    g_method_args = 0;
    return v;
}
__attribute__((export_name("method_call")))
int64_t qz_guest_method_call(int64_t recv, int32_t mid, int64_t a0, int64_t a1,
                             int64_t a2, int64_t a3, int64_t ovf)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    /* mid 高 8 位 = 实参个数 + 1（≤4；0 = 旧约定），低 24 位 = 字符串 id。 */
    int p_enc = (int)(((uint32_t)mid) >> 24);
    int p_argc = p_enc ? p_enc - 1 : -1;
    mid &= 0xFFFFFF;
    size_t nlen = 0;
    const char *mname = qz_str_by_id(mid, &nlen);
    if (!mname) return 0;
    char nm[64];
    if (nlen >= sizeof(nm)) return 0;
    memcpy(nm, mname, nlen); nm[nlen] = '\0';
    /* emitter 给部分方法名加了 in-module 特化后缀（如 "reduce$i"）——按 '$' 截断，
     * 否则 strcmp("reduce$i","reduce") 失败，回调路径整段被跳过（静默返回 0）。*/
    { char *dq = strchr(nm, '$'); if (dq) *dq = '\0'; }
    /* 用户类实例（0x7FFE|off）：recv 内存 [off]=clsId → 沿 classMeta 继承链查
     * 方法槽，调蹦床。emitter 静态分派的类方法已蹦床化进共享表。 */
    uint64_t ru = (uint64_t)recv;
    /* 对象字面量方法：POJO 字段持闭包（object_set_method 写入）→ 带 receiver 调。
     * 必须独立于类实例分支，POJO tag 是 0x7FF9。 */
    if ((uint16_t)(ru >> 48) == 0x7FF9) {
        int32_t fi = qz_field_index(mid);
        uint32_t ioff = (uint32_t)(ru & 0xFFFFFFFFu);
        /* 0x7FF9 还用于宿主对象句柄（低 32 位是句柄表下标），只有落在
         * QZ_POJO_MIN_OFF 以上的才是内存块 POJO；否则会拿句柄下标当地址读。*/
        if (fi >= 0 && ioff >= QZ_POJO_MIN_OFF) {
            int32_t sz = 0; memcpy(&sz, (const void *)(uintptr_t)(ioff + 4), 4);
            uint32_t foff = (uint32_t)(fi + 1) * 8;
            if (foff + 8 <= (uint32_t)sz) {
                int64_t fv; memcpy(&fv, (const void *)(uintptr_t)(ioff + foff), 8);
                if (((uint64_t)fv >> 48) == 0x7FFF)
                    return qz_guest_closure_call(fv, a0, a1, a2, a3, ovf, recv);
            }
        }
    }
    if ((uint16_t)(ru >> 48) == 0x7FFE) {
        int32_t dynCls = qz_clsvalue_of(recv);
        if (dynCls >= 0) {
            /* 类值接收者 = 静态方法调用：沿 classMeta 父链查 statics 段。
             * self 传类值句柄（静态方法体内 this.x 经 static_get_dyn 按 clsId 取）。*/
            int32_t n;
            int32_t slot = qz_clsmeta_static_chain(dynCls, mid, &n);
            if (slot) {
                qz_cls_fn fs = (qz_cls_fn)(uintptr_t)(uint32_t)slot;
                if (n > 4) {
                    g_method_ovf = ovf;
                    int64_t r = fs(recv, a0, a1, a2, a3);
                    g_method_ovf = 0;
                    return r;
                }
                return fs(recv, a0, a1, a2, a3);
            }
            qz_dyncls_loud(ctx, "调用方法");
            return 0;
        }
        uint32_t ioff = (uint32_t)(ru & 0xFFFFFFFFu);
        int32_t clsId; memcpy(&clsId, (const unsigned char *)(uintptr_t)ioff, 4);
        /* mid 是 strId，classMeta 里 nameStrId 也是 strId（同表）→ 直接比对 */
        int32_t n = 0, restf = 0;
        int32_t slot = qz_clsmeta_method_info(clsId, mid, &n, &restf);
        if (slot) {
            int32_t owner = clsId, ownN = 0;
            int32_t ownSlot = qz_clsmeta_method_chain(clsId, mid, &ownN, &owner);
            if (ownSlot) slot = ownSlot;
            /* 计算属性名方法：别名槽由 class_add_method_dyn 注册，原型对象只含合成名
             *（$cN）不物化运行期名，不能按原型属性比对覆盖；直接走元数据槽。*/
            if (!qz_dynmeth_find(clsId, mid, 0, NULL, NULL)) {
            { JSValue proto = qz_class_proto_obj(ctx, owner);
              JSValue key = qz_meta_key_js(ctx, mid);
              JSAtom a = JS_ValueToAtom(ctx, key);
              JS_FreeValue(ctx, key);
              if (a != JS_ATOM_NULL) {
                  JSValue pv = JS_GetProperty(ctx, proto, a);
                  JSValue ex = qz_cls_inst_method_fn(ctx, owner, slot, n, restf, 0);
                  int isOrig = JS_IsStrictEqual(ctx, pv, ex);
                  JS_FreeValue(ctx, ex);
                  JS_FreeAtom(ctx, a);
                  JS_FreeValue(ctx, proto);
                  if (!isOrig) {
                      if (JS_IsFunction(ctx, pv)) {
                          JSValue argv[16];
                          int argc = qz_collect_args(ctx, argv, 16,
                              qz_tojs(ctx, a0), qz_tojs(ctx, a1),
                              qz_tojs(ctx, a2), qz_tojs(ctx, a3),
                              qz_tojs(ctx, ovf), p_argc);
                          JSValue self = qz_tojs(ctx, recv);
                          JSValue res = JS_Call(ctx, pv, self, argc, argv);
                          for (int ai = 0; ai < argc; ai++) JS_FreeValue(ctx, argv[ai]);
                          JS_FreeValue(ctx, self);
                          JS_FreeValue(ctx, pv);
                          if (!JS_IsException(res)) {
                              int64_t h = qz_ret(ctx, res);
                              JS_FreeValue(ctx, res);
                              return h;
                          }
                          JS_FreeValue(ctx, res);
                          JSValue exv = JS_GetException(ctx);
                          if (!JS_IsException(exv)) qz_set_throw(ctx, exv);
                          else JS_FreeValue(ctx, exv);
                          return (int64_t)((uint64_t)0x7FF9 << 48);
                      }
                      JS_FreeValue(ctx, pv);
                      qz_set_throw(ctx, JS_NewTypeError(ctx, "class prototype property is not a function"));
                      return (int64_t)((uint64_t)0x7FF9 << 48);
                  }
                  JS_FreeValue(ctx, pv);
              } else {
                  JS_FreeValue(ctx, proto);
              }
            }
            }
            qz_cls_fn f = (qz_cls_fn)(uintptr_t)(uint32_t)slot;
            int32_t nFix = restf ? (n - 1) : -1;
            if (nFix >= 0 && nFix < 4) {
                /* 动态派发的 rest 形参：调用点不知道形参表，宿主按 classMeta 的 n/rest 把
                 * args[nFix..] 打包成 wasm 数组（0x7FFB）落该槽（与 JS 宿主 dispatchMethCls 同语义）。 */
                int64_t flat[16]; int32_t flen = 0;
                flat[flen++] = a0; flat[flen++] = a1; flat[flen++] = a2; flat[flen++] = a3;
                if (((uint64_t)ovf >> 48) == 0x7FFB) {
                    uint32_t oo = (uint32_t)((uint64_t)ovf & 0xFFFFFFFFu);
                    int32_t olen = 0, odo = 0;
                    memcpy(&olen, (const void *)(uintptr_t)oo, 4);
                    memcpy(&odo, (const void *)(uintptr_t)(oo + 8), 4);
                    for (int32_t i = 1; i < olen && flen < 16; i++) {
                        int64_t ev; memcpy(&ev, (const void *)(uintptr_t)((uint32_t)odo + (uint32_t)i * 8u), 8);
                        flat[flen++] = ev;
                    }
                }
                JSValue ra = JS_NewArray(ctx);
                uint32_t rk = 0;
                for (int32_t i = nFix; i < flen; i++) {
                    uint64_t uv = (uint64_t)flat[i];
                    /* 前 4 槽按 argc 判存在（0 = 旧约定：undefined 占位）；溢出段恒存在。
                     * null 是真实实参，任何情况都不跳过。 */
                    if (i < 4 && (p_argc >= 0 ? i >= p_argc : uv == ((uint64_t)0x7FF9 << 48))) continue;
                    JS_SetPropertyUint32(ctx, ra, rk++, qz_tojs(ctx, flat[i]));
                }
                int64_t rh = qz_new_arr_from_js(ctx, ra);
                JS_FreeValue(ctx, ra);
                int64_t call[5];
                call[0] = recv;
                for (int32_t i = 0; i < nFix; i++) call[i + 1] = flat[i];
                call[nFix + 1] = rh;
                for (int32_t i = nFix + 2; i < 5; i++) call[i] = (int64_t)((uint64_t)0x7FF9 << 48);
                return f(call[0], call[1], call[2], call[3], call[4]);
            }
            if (n > 4) {
                g_method_ovf = ovf;
                int64_t r = f(recv, a0, a1, a2, a3);
                g_method_ovf = 0;
                return r;
            }
            return f(recv, a0, a1, a2, a3);
        }
        /* 字段持闭包（类字段默认箭头 `m = ()=>…`）作方法调用：o.m() 里 m 是**字段**不是方法 →
         * 直接调用字段槽里的闭包（mirror JS 宿主 method_call 的字段分支）。此前未命中方法即落空 → 静默 0。 */
        { int32_t fi = qz_field_index(mid);
          if (fi >= 0 && ioff >= 8) {
              int32_t sz = 0; memcpy(&sz, (const void *)(uintptr_t)(ioff + 4), 4);
              uint32_t foff = (uint32_t)(fi + 1) * 8;
              if (foff + 8 <= (uint32_t)sz) {
                  int64_t fv; memcpy(&fv, (const void *)(uintptr_t)(ioff + foff), 8);
                  if (((uint64_t)fv >> 48) == 0x7FFF)
                      return qz_guest_closure_call(fv, a0, a1, a2, a3, ovf, recv);
              }
          } }
    }
    if ((uint16_t)(ru >> 48) == 0x7FFD && g_clsmeta_base) {  // 宿主承载实例（extends 内建）：__qzClsId → classMeta 方法链；未命中落下方内建/JS 方法（继承的 Map/Set/Date 方法）
        JSValue o = qz_tojs(ctx, recv);
        JSValue cidv = JS_GetPropertyStr(ctx, o, "__qzClsId");
        int32_t cid = -1;
        if (JS_IsNumber(cidv)) { int32_t ci = -1; JS_ToInt32(ctx, &ci, cidv); cid = ci; }
        JS_FreeValue(ctx, cidv); JS_FreeValue(ctx, o);
        if (cid >= 0) {
            int32_t nn; int32_t slot = qz_clsmeta_method_chain(cid, mid, &nn, NULL);
            if (slot) { qz_cls_fn f = (qz_cls_fn)(uintptr_t)(uint32_t)slot; return f(recv, a0, a1, a2, a3); }
        }
    }
    /* 数组 + 闭包回调（map/filter/forEach/reduce/find/findIndex/some/every）：
     * **不能**把回调交给 JS 内建。qz_tojs(闭包值) 不物化（C 侧回调 wasm 会崩），
     * 内建会收到 undefined 回调 → 静默错值（返回空数组/undefined）。
     * 这里自己遍历：回调经 closure_call 走 call_indirect，实参与结果全程 tagged。*/
    /* sort/toSorted 自实现稳定归并（勿交内建：引擎排序实现相关，矛盾 comparator 下
     * 两档会分序；稳定性 ES2019 也要求 cmp=0 保序）。比较器不可调时不接手 →
     * 内建路径抛 TypeError。*/
    if (!strcmp(nm, "sort") || !strcmp(nm, "toSorted")) {
        int64_t r = qz_arr_sort_op(recv, a0, !strcmp(nm, "toSorted"));
        if (r != QZ_NO_CALLBACK_OP) return r;
    }
    if (qz_is_closure_like(a0)) {
        int64_t r = qz_array_callback_op(recv, nm, a0, a1, p_argc);
        if (r != QZ_NO_CALLBACK_OP) return r;
    }
    JSValue r = qz_tojs(ctx, recv);
    JSValue fn = JS_GetPropertyStr(ctx, r, nm);
    int64_t out = 0;
    if (JS_IsFunction(ctx, fn)) {
        JSValue argv[16];
        int argc = qz_collect_args(ctx, argv, 16,
                                   qz_tojs(ctx, a0), qz_tojs(ctx, a1),
                                   qz_tojs(ctx, a2), qz_tojs(ctx, a3),
                                   qz_tojs(ctx, ovf), p_argc);
        JSValue res = JS_Call(ctx, fn, r, argc, argv);
        for (int i = 0; i < argc; i++) JS_FreeValue(ctx, argv[i]);
        /* 原地变异方法（reverse/sort/splice/push/pop/shift/unshift/fill/copyWithin）
         * 改的是 JS 数组 → 必须写回 wasm 内存，否则后续元素读仍是旧值。*/
        if (!JS_IsException(res) && ((uint64_t)recv >> 48) == 0x7FFB)
            qz_arr_writeback((uint32_t)((uint64_t)recv & 0xFFFFFFFFu), r);
        if (!JS_IsException(res)) { out = qz_ret(ctx, res); JS_FreeValue(ctx, res); }
        else {
            /* Propagate to the wasm caller's __err: swallowing it turned every
             * try/catch around a host method into a no-op (repeat(-1), JSON.parse...). */
            JSValue ex = JS_GetException(ctx);
            if (!JS_IsException(ex)) qz_set_throw(ctx, ex);
            else JS_FreeValue(ctx, ex);
        }
    } else if (JS_IsException(fn)) {
        JSValue ex = JS_GetException(ctx);
        if (!JS_IsException(ex)) qz_set_throw(ctx, ex);
        else JS_FreeValue(ctx, ex);
        out = (int64_t)((uint64_t)0x7FF9 << 48);
    } else {
        qz_set_throw(ctx, JS_NewTypeError(ctx, "%s is not a function", nm));
        out = (int64_t)((uint64_t)0x7FF9 << 48);
    }
    JS_FreeValue(ctx, fn); JS_FreeValue(ctx, r);
    return out;
}

/* funcref 表容量来源：wasm-ld 按「被取地址的函数数」定 __indirect_function_table
 * 大小（本模块 export-table 导出）。这个数随链接内容变化（实测从 514 涨到 516/522），
 * 不是稳定常量：emitter 的 INMOD_TABLE_CAP 只是兜底快照，持有宿主模块的调用方必须
 * 把表的实际长度作为 inModuleTableCap 传进去。产物 import 同表后用 table.grow 扩容，
 * 再 table.init 把蹦床装到「宿主表长 + i」的槽位；基址取错会覆盖宿主已有表项。
 * 此前曾用一段 void* 占位数组试图撑大表，但 void* 不进 elem 段、不贡献表项，已删除。*/

/* 闭包调用：闭包值 [off]=蹦床表槽 [off+4]=envIdx [off+8]=arity [off+12]=nameStrId。
 *
 * 分派的是一张**共享 funcref 表**（产物 import qz.__indirect_function_table，
 * 由本模块 --export-table --growable-table 导出）。表项是产物里的蹦床，签名固定
 * (i32 env, i64 a0..a3, i64 ovf) → i64，故这里只需一种函数指针类型。
 * 蹦床内部按自己的形参个数精确转发，并自行处理 synthThis/rest 的槽位重排——
 * 这些语义在 emit 期就已确定，C 侧不需要知道。*/
/* 闭包蹦床：(i32 env, i64 a0..a3, i64 ovf) — emitter 统一 6 参；env 是 i32。 */
typedef int64_t (*qz_lam_fn)(int32_t, int64_t, int64_t, int64_t, int64_t, int64_t);
/* 类方法蹦床：(i64 self, i64 a0..a3) — self 是 tagged 实例句柄。 */
typedef int64_t (*qz_cls_fn)(int64_t, int64_t, int64_t, int64_t, int64_t);

/* 表槽号 → 函数指针：clang 把它编成 call_indirect。槽号来自产物蹦床分配
 * （emitter: INMOD_TABLE_CAP + i），与本模块导出的同一张 funcref 表对齐。*/
static int64_t qz_lam_dispatch(int32_t slot, int32_t env, int64_t a0, int64_t a1,
                               int64_t a2, int64_t a3, int64_t ovf)
{
    qz_lam_fn f = (qz_lam_fn)(uintptr_t)(uint32_t)slot;
    return f(env, a0, a1, a2, a3, ovf);
}

/* closure_call(handle, a0..a3, ovf, recv) → i64
 * handle 是闭包值句柄（0x7FFF|off）；宿主函数句柄（0x7FF9|idx）走 JS 调用。*/
__attribute__((export_name("closure_call")))
int64_t qz_guest_closure_call(int64_t handle, int64_t a0, int64_t a1, int64_t a2,
                              int64_t a3, int64_t ovf, int64_t recv)
{
    if (!g_current_rt) return 0;
    uint64_t u = (uint64_t)handle;
    uint16_t tag = (uint16_t)(u >> 48);

    if (tag == 0x7FF9 || tag == 0x7FFD) {          /* 宿主函数句柄 → 取 JS 函数直接调 */
        JSContext *ctx = qz_get_active_jsctx(g_current_rt);
        if (!ctx) return 0;
        JSValue fn = qz_tojs(ctx, handle);
        if (!JS_IsFunction(ctx, fn)) {
            JS_FreeValue(ctx, fn);
            qz_set_throw(ctx, JS_NewTypeError(ctx, "closure_call: value is not callable"));
            return 0;
        }
        JSValue argv[16];
        int argc = qz_collect_args(ctx, argv, 4, qz_tojs(ctx, a0), qz_tojs(ctx, a1),
                                   qz_tojs(ctx, a2), qz_tojs(ctx, a3), JS_UNDEFINED, -1);
        if (ovf != QZ_UNDEF_HANDLE && ovf != 0) {
            JSValue ov = qz_tojs(ctx, ovf);
            JSValue lv = JS_GetPropertyStr(ctx, ov, "length");
            int32_t n = 0;
            JS_ToInt32(ctx, &n, lv);
            JS_FreeValue(ctx, lv);
            for (int32_t i = 0; i < n && argc < 16; i++)
                argv[argc++] = JS_GetPropertyUint32(ctx, ov, (uint32_t)i);
            JS_FreeValue(ctx, ov);
        }
        JSValue self = qz_tojs(ctx, recv);
        int64_t out = 0;
        JSValue res = JS_Call(ctx, fn, self, argc, argv);
        for (int i = 0; i < argc; i++) JS_FreeValue(ctx, argv[i]);
        if (!JS_IsException(res)) { out = qz_ret(ctx, res); JS_FreeValue(ctx, res); }
        else {
            JS_FreeValue(ctx, res);
            JSValue ex = JS_GetException(ctx);
            if (!JS_IsException(ex)) qz_set_throw(ctx, ex); else JS_FreeValue(ctx, ex);
        }
        JS_FreeValue(ctx, self); JS_FreeValue(ctx, fn);
        return out;
    }
    if (tag != 0x7FFF && tag != 0x7FFB) {   /* 非闭包值（数字/字符串/undefined 等）→ TypeError */
        JSContext *ctx = qz_get_active_jsctx(g_current_rt);
        if (ctx) qz_set_throw(ctx, JS_NewTypeError(ctx, "closure_call: value is not callable"));
        return 0;
    }

    uint32_t off = (uint32_t)(u & 0xFFFFFFFFu);
    extern uint32_t qz_bump_base_addr(void);
    /* 闭包值可能与切换前 arena 布局一致；直接读当前线性内存。*/
    const unsigned char *p = (const unsigned char *)(uintptr_t)0;
    (void)p;
    int32_t slot, env;
    memcpy(&slot, (const void *)(uintptr_t)off, 4);
    memcpy(&env, (const void *)(uintptr_t)(off + 4), 4);
    if (qz_lam_synth_this(slot))
        return qz_lam_dispatch(slot, env, recv, a0, a1, a2, ovf);
    if (tag == 0x7FFF) {
        int32_t arity = 0, flags = 0;
        memcpy(&arity, (const void *)(uintptr_t)(off + 8), 4);
        memcpy(&flags, (const void *)(uintptr_t)(off + 16), 4);
        if ((flags & 2) && !qz_lam_synth_this(slot)) {
            int restIdx = arity > 0 ? arity - 1 : 0;
            JSContext *ctx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
            if (ctx && restIdx <= 3) {
                if (ovf != QZ_UNDEF_HANDLE && ovf != 0) {
                    JSValue ov = qz_tojs(ctx, ovf);
                    if (JS_IsArray(ov)) {
                        JSValue lv = JS_GetPropertyStr(ctx, ov, "length");
                        double f = 0; JS_ToFloat64(ctx, &f, lv); JS_FreeValue(ctx, lv);
                        uint32_t olen = (uint32_t)f;
                        JSValue arr = JS_NewArray(ctx);
                        uint32_t k = 0;
                        int64_t sl[3] = { a0, a1, a2 };
                        for (int i = restIdx; i < 3; i++)
                            JS_SetPropertyUint32(ctx, arr, k++, qz_tojs(ctx, sl[i]));
                        for (uint32_t i = 0; i < olen; i++)
                            JS_SetPropertyUint32(ctx, arr, k++, JS_GetPropertyUint32(ctx, ov, i));
                        int64_t rh = qz_ret(ctx, arr);
                        JS_FreeValue(ctx, arr);
                        if (restIdx == 0) a0 = rh;
                        else if (restIdx == 1) a1 = rh;
                        else if (restIdx == 2) a2 = rh;
                        else a3 = rh;
                    }
                    JS_FreeValue(ctx, ov);
                } else {
                    int64_t sl[4] = { a0, a1, a2, a3 };
                    int64_t cur = sl[restIdx];
                    int already = 0;
                    if (cur != QZ_UNDEF_HANDLE && cur != 0) {
                        if (((uint64_t)cur >> 48) == 0x7FFB) already = 1;
                        else {
                            JSValue cv = qz_tojs(ctx, cur);
                            already = JS_IsArray(cv);
                            JS_FreeValue(ctx, cv);
                        }
                    }
                    if (!already) {
                        int last = restIdx - 1;
                        for (int i = restIdx; i < 4; i++)
                            if (sl[i] != QZ_UNDEF_HANDLE && sl[i] != 0) last = i;
                        JSValue arr = JS_NewArray(ctx);
                        uint32_t k = 0;
                        for (int i = restIdx; i <= last; i++)
                            JS_SetPropertyUint32(ctx, arr, k++, qz_tojs(ctx, sl[i]));
                        int64_t rh = qz_ret(ctx, arr);
                        JS_FreeValue(ctx, arr);
                        if (restIdx == 0) a0 = rh;
                        else if (restIdx == 1) a1 = rh;
                        else if (restIdx == 2) a2 = rh;
                        else a3 = rh;
                    }
                }
            }
        }
    }
    return qz_lam_dispatch(slot, env, a0, a1, a2, a3, ovf);
}
/* oom() → void：bump arena 越界（emitter qzs_ckmem 调用）。抛 RangeError 让 JS 层 catch，
 * 替代 unreachable trap（整实例不可恢复）。QuickJS wasm 调用返回时 runtime 检测
 * pending exception 并 unwind。*/
__attribute__((export_name("oom")))
void qz_guest_oom(void)
{
    JSContext *ctx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
    if (ctx) JS_ThrowRangeError(ctx, "qz arena exhausted: bump heap overflowed literal segment");
}

/* closure_call_spread(handle, arr) → i64：实参数组摊平后调用（≤4 参）。*/
/* 数组元素个数（tagged 数组：句柄低 32 位 = 长度前缀+元素数组）。
 * g_current_rt/ctx 为 NULL 时返回 0（裸露调用方不得解引用）。*/
static int32_t qz_arr_len(int64_t arr)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    JSValue a = qz_tojs(ctx, arr);
    JSValue lv = JS_GetPropertyStr(ctx, a, "length");
    int32_t n = 0; JS_ToInt32(ctx, &n, lv);
    JS_FreeValue(ctx, lv); JS_FreeValue(ctx, a);
    return n;
}

static int64_t qz_arr_at(int64_t arr, int32_t i)
{
    if (!g_current_rt) return (int64_t)((uint64_t)0x7FF9 << 48);
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return (int64_t)((uint64_t)0x7FF9 << 48);
    JSValue a = qz_tojs(ctx, arr);
    JSValue v = JS_GetPropertyUint32(ctx, a, (uint32_t)i);
    int64_t r = qz_ret(ctx, v);
    JS_FreeValue(ctx, a);
    return r;
}

/* 索引是否存在（区分空槽与显式 undefined）；回调方法按 HasProperty 跳过空槽。*/
static int qz_arr_has(int64_t arr, int32_t i)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    JSValue a = qz_tojs(ctx, arr);
    JSAtom at = JS_NewAtomUInt32(ctx, (uint32_t)i);
    int has = at != JS_ATOM_NULL ? JS_HasProperty(ctx, a, at) : 0;
    if (has < 0) JS_FreeValue(ctx, JS_GetException(ctx));
    if (at != JS_ATOM_NULL) JS_FreeAtom(ctx, at);
    JS_FreeValue(ctx, a);
    return has > 0;
}

/* 回调返回值 → 真假（走 tagged truthy 语义：数值非零/非空串/对象/true）。*/
static int qz_tagged_truthy(int64_t v);

/* 数组 + 闭包回调：map/filter/forEach/reduce/find/findIndex/some/every。
 * 返回 tagged 结果；不认识的组合返回 QZ_NO_CALLBACK_OP（交回内建路径）。*/
static int64_t qz_array_callback_op(int64_t recv, const char *nm, int64_t cb, int64_t seed, int argc)
{
    if (!g_current_rt) return QZ_NO_CALLBACK_OP;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return QZ_NO_CALLBACK_OP;
    if (((uint64_t)recv >> 48) != 0x7FFB) {
        JSValue rv = qz_tojs(ctx, recv);
        int isArr = JS_IsArray(rv);
        JS_FreeValue(ctx, rv);
        if (!isArr) return QZ_NO_CALLBACK_OP;   /* Map/Set 等带 forEach 的非数组接收者走宿主方法 */
    }
    int32_t n = qz_arr_len(recv);
    if (n < 0) return QZ_NO_CALLBACK_OP;
    int64_t undef = ((int64_t)0x7FF9) << 48;

    if (!strcmp(nm, "findLast") || !strcmp(nm, "findLastIndex")) {
        int isIdx = !strcmp(nm, "findLastIndex");
        int32_t len = qz_arr_len(recv);
        for (int32_t i = len - 1; i >= 0; i--) {
            int64_t el = qz_arr_at(recv, i);
            int64_t rv = qz_guest_closure_call(cb, el, qz_ret(ctx, JS_NewInt32(ctx, i)), recv, undef, undef, seed);
            if (g_wasm_threw_set || g_throw_set) return undef;
            if (qz_tagged_truthy(rv)) return isIdx ? qz_ret(ctx, JS_NewInt32(ctx, i)) : el;
        }
        return isIdx ? qz_ret(ctx, JS_NewInt32(ctx, -1)) : undef;
    }
    if (!strcmp(nm, "map") || !strcmp(nm, "filter") || !strcmp(nm, "forEach")
        || !strcmp(nm, "find") || !strcmp(nm, "findIndex")
        || !strcmp(nm, "some") || !strcmp(nm, "every")) {
        JSValue out = JS_NewArray(ctx);
        int32_t oi = 0;
        int64_t scal = undef;
        int skipHoles = strcmp(nm, "find") != 0 && strcmp(nm, "findIndex") != 0;
        for (int32_t i = 0; i < n; i++) {
            if (skipHoles && !qz_arr_has(recv, i)) continue;
            int64_t el = qz_arr_at(recv, i);
            /* 第 4 槽 = thisArg（map/filter/forEach/find/findIndex/some/every 的第 2 实参）；
             * 作为 closure_call 的 recv 传给带合成 this 的 lambda。 */
            int64_t rv = qz_guest_closure_call(cb, el, qz_ret(ctx, JS_NewInt32(ctx, i)), recv, undef, undef, seed);
            if (g_wasm_threw_set || g_throw_set) { JS_FreeValue(ctx, out); return undef; }
            if (!strcmp(nm, "map")) { JS_SetPropertyUint32(ctx, out, (uint32_t)i, qz_tojs(ctx, rv)); }
            else if (!strcmp(nm, "filter")) { if (qz_tagged_truthy(rv)) JS_SetPropertyUint32(ctx, out, (uint32_t)oi++, qz_tojs(ctx, el)); }
            else if (!strcmp(nm, "forEach")) { /* 丢弃 */ }
            else if (!strcmp(nm, "find")) { if (qz_tagged_truthy(rv)) { scal = el; goto done; } }
            else if (!strcmp(nm, "findIndex")) { if (qz_tagged_truthy(rv)) { scal = qz_ret(ctx, JS_NewInt32(ctx, i)); goto done; } }
            else if (!strcmp(nm, "some")) { if (qz_tagged_truthy(rv)) { scal = ((int64_t)0x7FFC << 48) | 1; goto done; } }
            else if (!strcmp(nm, "every")) { if (!qz_tagged_truthy(rv)) { scal = ((int64_t)0x7FFC << 48); goto done; } }
        }
        if (!strcmp(nm, "find")) { JS_FreeValue(ctx, out); return undef; }
        if (!strcmp(nm, "findIndex")) { JS_FreeValue(ctx, out); return qz_ret(ctx, JS_NewInt32(ctx, -1)); }
        if (!strcmp(nm, "some")) { JS_FreeValue(ctx, out); return ((int64_t)0x7FFC << 48); }
        if (!strcmp(nm, "every")) { JS_FreeValue(ctx, out); return ((int64_t)0x7FFC << 48) | 1; }
        if (!strcmp(nm, "forEach")) { JS_FreeValue(ctx, out); return undef; }
        if (!strcmp(nm, "map")) JS_SetPropertyStr(ctx, out, "length", JS_NewInt32(ctx, n));
        { int64_t rr = qz_ret(ctx, out); JS_FreeValue(ctx, out); return rr; }
    done:
        JS_FreeValue(ctx, out);
        return scal;
    }
    if (!strcmp(nm, "reduceRight")) {
        int64_t acc = seed;
        int32_t start = n - 1;
        int hasSeed = argc >= 0 ? argc > 1 : seed != undef;
        if (!hasSeed) {
            int32_t first = -1;
            for (int32_t i = n - 1; i >= 0; i--) if (qz_arr_has(recv, i)) { first = i; break; }
            if (first < 0) {
                qz_set_throw(ctx, JS_NewTypeError(ctx, "Reduce of empty array with no initial value"));
                return undef;
            }
            acc = qz_arr_at(recv, first); start = first - 1;
        }
        for (int32_t i = start; i >= 0; i--) {
            if (!qz_arr_has(recv, i)) continue;
            int64_t el = qz_arr_at(recv, i);
            acc = qz_guest_closure_call(cb, acc, el, qz_ret(ctx, JS_NewInt32(ctx, i)), recv, undef, undef);
            if (g_wasm_threw_set || g_throw_set) return undef;
        }
        return acc;
    }
    if (!strcmp(nm, "reduce")) {
        /* 初值判定不能用「值为 0」——`reduce(f, 0)` 的初值就是 0。
         * emitter 约定：无条件传 a1 作初值（语法上无初值时传 undefined 句柄 0x7FF9|0）。*/
        int64_t acc = seed;
        int32_t start = 0;
        /* 初值是否提供：argc ≥ 0 时由实参个数判定（显式 undefined 也是初值）；
         * 旧约定（argc < 0）只能看值是否为 undefined 句柄。 */
        int hasSeed = argc >= 0 ? argc > 1 : seed != (int64_t)(((uint64_t)0x7FF9) << 48);
        if (!hasSeed) {
            int32_t first = -1;
            for (int32_t i = 0; i < n; i++) if (qz_arr_has(recv, i)) { first = i; break; }
            /* 空数组/全空槽无初值 → JS 语义抛 TypeError（与宿主档 a.reduce(fn) 一致）。
             * C 侧 JS_Throw* 不可达产物 __err，故经 qz_set_throw 存槽，由 emitter
             * _emitErrCheck 调 qz.take_err 取回写入 __err → catch 绑定拿到 TypeError 句柄。 */
            if (first < 0) {
                qz_set_throw(ctx, JS_NewTypeError(ctx, "Reduce of empty array with no initial value"));
                return undef;   /* 返回值被 errcheck 丢弃（__err≠0 → 转 catch） */
            }
            acc = qz_arr_at(recv, first); start = first + 1;
        }
        for (int32_t i = start; i < n; i++) {
            if (!qz_arr_has(recv, i)) continue;
            int64_t el = qz_arr_at(recv, i);
            int64_t nv = qz_guest_closure_call(cb, acc, el, qz_ret(ctx, JS_NewInt32(ctx, i)), recv, undef, undef);
            if (g_wasm_threw_set || g_throw_set) return undef;
            acc = nv;
        }
        return acc;
    }
    return QZ_NO_CALLBACK_OP;
}

/* ── sort / toSorted：确定性稳定归并（两档同形，不委托宿主引擎）──────────────
 * 为什么自己排：引擎的 Array.prototype.sort 是实现相关的——矛盾 comparator（对相等
 * 元素恒返 ±1，非严格弱序）下 quickjs-ng 与 V8 的 TimSort 给出不同的序，而「同一段
 * TS 在两档跑出同一个序」是硬要求。归并的趟数、区间划分、平手取左全都固定 →
 * 比较调用序列由长度唯一确定，只要 comparator 每次给同样的数，两档逐位同序。
 * 顺带满足 ES2019 的稳定性要求（cmp=0 保原序）。
 * 语义对齐 ES Array.prototype.sort（SortIndexedProperties + SortCompare）：
 *   · undefined（含洞）不参与排序，落到尾部；
 *   · 无 comparator → ToString 后按 UTF-16 **码元**序比较（JS_ToCStringLenUTF16；
 *     UTF-8 字节序在代理对/落单代理上与码元序分叉，故不用 JS_ToCStringLen）；
 *   · comparator 结果 ToNumber，NaN 视作 +0（返回字符串/对象/undefined 都不报错）。
 * 与宿主档 qzvm.js 的 sortBitsInto 同算法——改一边必须同步另一边，否则两档分序。*/

/* 「空元素」位型：undefined（0x7FF9|0）与洞（0x7FF9|2，宿主档 HOLE 同值）。
 * null（0x7FF9|1）**不是**空元素，参与排序。*/
static int qz_bits_is_empty(int64_t b)
{
    uint64_t u = (uint64_t)b;
    return (u >> 48) == 0x7FF9 && (((uint32_t)u == 0u) || ((uint32_t)u == 2u));
}

/* 元素位读写。0x7FFB 是 wasm 内存块（[len][cap][dataOff] + i64×cap）→ 直读槽，
 * 元素身份（POJO/实例句柄）原样搬运；其余载体是宿主 JS 数组句柄（本档 map/filter/
 * slice 的结果就是 JS 数组）→ 经属性读写，与本档既有数组路径同形。*/
typedef struct { JSContext *ctx; int isBlock; uint32_t dataOff; JSValue arr; } qz_av;

static int64_t qz_av_get(qz_av *av, int32_t i)
{
    if (av->isBlock) {
        int64_t el = 0;
        memcpy(&el, (const void *)(uintptr_t)(av->dataOff + (uint32_t)i * 8u), 8);
        return el;
    }
    JSValue v = JS_GetPropertyUint32(av->ctx, av->arr, (uint32_t)i);
    int64_t b = qz_ret(av->ctx, v);
    JS_FreeValue(av->ctx, v);
    return b;
}

static void qz_av_set(qz_av *av, int32_t i, int64_t b)
{
    if (av->isBlock) {
        memcpy((void *)(uintptr_t)(av->dataOff + (uint32_t)i * 8u), &b, 8);
        return;
    }
    JS_SetPropertyUint32(av->ctx, av->arr, (uint32_t)i, qz_tojs(av->ctx, b));
}

/* 三路比较（-1/0/1）。*err=1 → ToString/ToNumber 抛了错，调用方中止并把错交给产物
 * 的 __err 路径。comparator 自身内部的抛错由闭包体的 _emitErrCheck 负责（与本档
 * map/filter 的回调路径同边界）。*/
static int qz_sort_cmp(int64_t x, int64_t y, int64_t cb, int hasCb, int *err)
{
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    int64_t undef = (int64_t)((uint64_t)0x7FF9 << 48);
    if (!hasCb) {
        JSValue vx = qz_tojs(ctx, x), vy = qz_tojs(ctx, y);
        JSValue sx = JS_ToString(ctx, vx), sy = JS_ToString(ctx, vy);
        JS_FreeValue(ctx, vx); JS_FreeValue(ctx, vy);
        int bad = JS_IsException(sx) || JS_IsException(sy);     /* Symbol 元素 → TypeError */
        int r = 0;
        if (!bad) {
            size_t lx = 0, ly = 0;
            const uint16_t *px = JS_ToCStringLenUTF16(ctx, &lx, sx);
            const uint16_t *py = JS_ToCStringLenUTF16(ctx, &ly, sy);
            if (!px || !py) bad = 1;
            else {
                size_t mn = lx < ly ? lx : ly;
                for (size_t i = 0; i < mn; i++)
                    if (px[i] != py[i]) { r = px[i] < py[i] ? -1 : 1; break; }
                if (!r) r = lx < ly ? -1 : (lx > ly ? 1 : 0);
            }
            if (px) JS_FreeCStringUTF16(ctx, px);
            if (py) JS_FreeCStringUTF16(ctx, py);
        }
        if (!JS_IsException(sx)) JS_FreeValue(ctx, sx);
        if (!JS_IsException(sy)) JS_FreeValue(ctx, sy);
        if (bad) { *err = 1; return 0; }
        return r;
    }
    /* 比较器按规范以 this=undefined 调用（第 3 实参也不给）。 */
    int64_t rv = qz_guest_closure_call(cb, x, y, undef, undef, undef, undef);
    if (g_wasm_threw_set || g_throw_set) { *err = 1; return 0; }
    JSValue v = qz_tojs(ctx, rv);
    double d = 0;
    int rc = JS_ToFloat64(ctx, &d, v);
    JS_FreeValue(ctx, v);
    if (rc != 0) { *err = 1; return 0; }
    if (d != d) return 0;                    /* 规范：NaN 视作 +0（相等，保序） */
    return d > 0 ? 1 : (d < 0 ? -1 : 0);
}

/* 比较器是否可用（wasm 闭包 / 宿主函数）。不可调（null、数字、普通对象）时不接手，
 * 交回内建路径 —— Array.prototype.sort 会抛 TypeError（规范），比静默排序正确。*/
static int qz_sort_cb_ok(JSContext *ctx, int64_t cb)
{
    uint16_t t = (uint16_t)((uint64_t)cb >> 48);
    if (t == 0x7FFF || t == 0x7FFD) return 1;
    if (t == 0x7FF9) {
        JSValue f = qz_tojs(ctx, cb);
        int ok = JS_IsFunction(ctx, f);
        JS_FreeValue(ctx, f);
        return ok;
    }
    return 0;
}

/* 比较器错误文案里的值形态。V8 渲染时**不调**用户 toString（`{toString(){…}}` 得
 * "[object Object]"），故这里也只取内建形态；对象在 V8 是引擎内部形（#<Object>），
 * 不复刻 —— 两档的契约是 TypeError 种类 + 可捕获性，不是对象文本。 */
static void qz_sort_cb_display(JSContext *ctx, int64_t cb, char *out, size_t osz)
{
    uint16_t t = (uint16_t)((uint64_t)cb >> 48);
    snprintf(out, osz, "%s", "[object Object]");
    if (t == 0x7FF9 && (uint32_t)((uint64_t)cb & 0xFFFFFFFFu) == 1u) { snprintf(out, osz, "null"); return; }
    JSValue v = qz_tojs(ctx, cb);
    int vt = JS_VALUE_GET_NORM_TAG(v);
    if (vt == JS_TAG_SYMBOL) {
        /* 无公开的 symbol→atom API（js_symbol_to_atom 是引擎内部），走规范自身的
         * Symbol.prototype.description getter 取描述。 */
        JSValue d = JS_GetPropertyStr(ctx, v, "description");
        size_t l = 0;
        const char *s = JS_IsUndefined(d) ? NULL : JS_ToCStringLen(ctx, &l, d);
        if (s) { snprintf(out, osz, "Symbol(%.*s)", (int)l, s); JS_FreeCString(ctx, s); }
        else snprintf(out, osz, "Symbol()");
        JS_FreeValue(ctx, d);
    } else if (vt == JS_TAG_STRING || vt == JS_TAG_INT || vt == JS_TAG_FLOAT64
               || vt == JS_TAG_BOOL || vt == JS_TAG_BIG_INT) {
        size_t l = 0;
        const char *s = JS_ToCStringLen(ctx, &l, v);        /* 内建 toString，无用户代码 */
        if (s) { snprintf(out, osz, "%.*s", (int)l, s); JS_FreeCString(ctx, s); }
    }
    JS_FreeValue(ctx, v);
}

/* 返回 QZ_NO_CALLBACK_OP 表示不接手（交回内建路径）。toSorted 为真时不改 recv。*/
static int64_t qz_arr_sort_op(int64_t recv, int64_t cb, int toSorted)
{
    if (!g_current_rt) return QZ_NO_CALLBACK_OP;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return QZ_NO_CALLBACK_OP;
    int64_t undef = (int64_t)((uint64_t)0x7FF9 << 48);

    qz_av av; av.ctx = ctx; av.isBlock = 0; av.dataOff = 0; av.arr = JS_UNDEFINED;
    av.isBlock = ((uint16_t)((uint64_t)recv >> 48)) == 0x7FFB;
    int32_t n = 0;
    if (av.isBlock) {
        uint32_t aoff = (uint32_t)((uint64_t)recv & 0xFFFFFFFFu);
        memcpy(&n, (const void *)(uintptr_t)aoff, 4);
        memcpy(&av.dataOff, (const void *)(uintptr_t)(aoff + 8), 4);
        if (n < 0) n = 0;
    } else {
        av.arr = qz_tojs(ctx, recv);
        if (!JS_IsArray(av.arr)) { JS_FreeValue(ctx, av.arr); return QZ_NO_CALLBACK_OP; }
        JSValue lv = JS_GetPropertyStr(ctx, av.arr, "length");
        if (JS_ToInt32(ctx, &n, lv) != 0 || n < 0) n = 0;
        JS_FreeValue(ctx, lv);
    }
    int hasCb = !qz_bits_is_empty(cb);
    if (hasCb && !qz_sort_cb_ok(ctx, cb)) {
        /* 规范：comparefn 非 undefined 且不可调 → TypeError。不能交回内建路径：
         * method_call 的通用分支会吞掉 JS_Call 的异常（返回 0 = 静默错值）。 */
        char disp[64];
        qz_sort_cb_display(ctx, cb, disp, sizeof disp);
        JS_FreeValue(ctx, av.arr);
        qz_set_throw(ctx, JS_NewTypeError(ctx, "The comparison function must be either a function or undefined: %s", disp));
        return undef;
    }

    int64_t *it = (int64_t *)malloc((size_t)(n > 0 ? n : 1) * sizeof(int64_t));
    int64_t *tmp = (int64_t *)malloc((size_t)(n > 0 ? n : 1) * sizeof(int64_t));
    if (!it || !tmp) {
        free(it); free(tmp); JS_FreeValue(ctx, av.arr);
        return QZ_NO_CALLBACK_OP;                       /* 分配失败：交回内建，不静默错值 */
    }
    int32_t m = 0;
    for (int32_t i = 0; i < n; i++) {
        int64_t el = qz_av_get(&av, i);
        if (!qz_bits_is_empty(el)) it[m++] = el;
    }
    int err = 0;
    for (int64_t width = 1; width < m && !err; width *= 2) {
        for (int64_t left = 0; left + width < m && !err; left += 2 * width) {
            int64_t mid = left + width, right = left + 2 * width;
            if (right > m) right = m;
            int64_t i = left, j = mid, k = left;
            while (i < mid && j < right)
                tmp[k++] = qz_sort_cmp(it[i], it[j], cb, hasCb, &err) <= 0 ? it[i++] : it[j++];
            while (i < mid) tmp[k++] = it[i++];
            while (j < right) tmp[k++] = it[j++];
            for (int64_t t = left; t < right; t++) it[t] = tmp[t];
        }
    }
    if (err) {
        free(it); free(tmp); JS_FreeValue(ctx, av.arr);
        if (!g_wasm_threw_set && !g_throw_set) {
            JSValue ex = JS_GetException(ctx);
            if (!JS_IsException(ex)) qz_set_throw(ctx, ex); else JS_FreeValue(ctx, ex);
        }
        return undef;
    }
    if (toSorted) {
        JSValue out = JS_NewArray(ctx);
        for (int32_t i = 0; i < m; i++) JS_SetPropertyUint32(ctx, out, (uint32_t)i, qz_tojs(ctx, it[i]));
        for (int32_t i = m; i < n; i++) JS_SetPropertyUint32(ctx, out, (uint32_t)i, JS_UNDEFINED);
        int64_t rr = qz_ret(ctx, out);
        JS_FreeValue(ctx, out);
        free(it); free(tmp);
        return rr;
    }
    /* 原地：长度不变（cap ≥ len 恒成立），尾部按本档「空」表示写 undefined。
     * V8 尾部留洞、本档数组载体无洞表示（与 map/filter 结果同形）——读回都是 undefined。*/
    for (int32_t i = 0; i < n; i++) qz_av_set(&av, i, i < m ? it[i] : undef);
    free(it); free(tmp);
    JS_FreeValue(ctx, av.arr);
    return recv;
}

__attribute__((export_name("closure_call_spread")))
int64_t qz_guest_closure_call_spread(int64_t handle, int64_t arr)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    JSValue a = qz_tojs(ctx, arr);
    if (!JS_IsArray(a)) { JS_FreeValue(ctx, a); return 0; }
    JSValue v0 = JS_GetPropertyUint32(ctx, a, 0);
    JSValue v1 = JS_GetPropertyUint32(ctx, a, 1);
    JSValue v2 = JS_GetPropertyUint32(ctx, a, 2);
    JSValue v3 = JS_GetPropertyUint32(ctx, a, 3);
    int64_t r = qz_guest_closure_call(handle, qz_ret(ctx, v0), qz_ret(ctx, v1),
                                      qz_ret(ctx, v2), qz_ret(ctx, v3), QZ_UNDEF_HANDLE, 0);
    JS_FreeValue(ctx, v0); JS_FreeValue(ctx, v1);
    JS_FreeValue(ctx, v2); JS_FreeValue(ctx, v3);
    JS_FreeValue(ctx, a);
    return r;
}

/* ── M6b: 通用调用族（call_value / call_named / fn_value / *_spread / arr_apply） ───
 * 闭包分支复用 closure_call 的表分派；宿主函数分支走 JS_Call。call_named
 * 按 nameStrId 在 globalThis 查找（宿主侧命名函数/类静态方法/内建）。
 *
 * 前向声明：qz_global_path / qz_builtin_lookup 定义于下方内建分派节。*/
static JSValue qz_global_path(JSContext *ctx, const char *name);
static JSValue qz_builtin_lookup(JSContext *ctx, const char *name);

/* call_value(v, a0..a3, ovf, recv) → i64：被调值是闭包(0x7FFF) 或宿主函数(0x7FF9)。*/
__attribute__((export_name("call_value")))
int64_t qz_guest_call_value(int64_t v, int64_t a0, int64_t a1, int64_t a2,
                            int64_t a3, int64_t ovf, int64_t recv)
{
    uint64_t u = (uint64_t)v;
    uint16_t h = (uint16_t)(u >> 48);
    if (h == 0x7FFF || h == 0x7FFB) return qz_guest_closure_call(v, a0, a1, a2, a3, ovf, recv);
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    if (h == 0x7FF9 || h == 0x7FFD) {
        JSValue fn = qz_tojs(ctx, v);
        if (!JS_IsFunction(ctx, fn)) {
            JS_FreeValue(ctx, fn);
            qz_set_throw(ctx, JS_NewTypeError(ctx, "call_value: value is not callable"));
            return 0;
        }
        JSValue argv[16];
        int argc = qz_collect_args(ctx, argv, 16, qz_tojs(ctx, a0), qz_tojs(ctx, a1),
                                   qz_tojs(ctx, a2), qz_tojs(ctx, a3), qz_tojs(ctx, ovf), -1);
        JSValue self = qz_tojs(ctx, recv);
        int64_t out = 0;
        JSValue res = JS_Call(ctx, fn, self, argc, argv);
        for (int i = 0; i < argc; i++) JS_FreeValue(ctx, argv[i]);
        if (!JS_IsException(res)) { out = qz_ret(ctx, res); JS_FreeValue(ctx, res); }
        else {
            JS_FreeValue(ctx, res);
            JSValue ex = JS_GetException(ctx);
            if (!JS_IsException(ex)) qz_set_throw(ctx, ex); else JS_FreeValue(ctx, ex);
        }
        JS_FreeValue(ctx, self); JS_FreeValue(ctx, fn);
        return out;
    }
    qz_set_throw(ctx, JS_NewTypeError(ctx, "call_value: value is not callable"));
    return 0;
}

/* call_named(nameId, argsArr, isNum) → i64：调 globalThis 上的命名函数。
 * argsArr 是实参数组句柄；isNum 非 0 表示目标 f64 ABI（结果按 f64 装 box）。*/
__attribute__((export_name("call_named")))
int64_t qz_guest_call_named(int32_t id, int64_t arr, int32_t isNum)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    size_t nlen = 0;
    const char *nm = qz_str_by_id(id, &nlen);
    if (!nm || nlen >= 128) return 0;
    char name[128];
    memcpy(name, nm, nlen); name[nlen] = '\0';
    JSValue fn = qz_global_path(ctx, name);
    if (!JS_IsFunction(ctx, fn)) { JS_FreeValue(ctx, fn); return 0; }
    JSValue a = qz_tojs(ctx, arr);
    JSValue argv[16]; int argc = 0;
    if (JS_IsArray(a)) {
        JSValue lv = JS_GetPropertyStr(ctx, a, "length");
        double f = 0; JS_ToFloat64(ctx, &f, lv); JS_FreeValue(ctx, lv);
        uint32_t len = (uint32_t)f;
        for (uint32_t i = 0; i < len && argc < 16; i++) argv[argc++] = JS_GetPropertyUint32(ctx, a, i);
    }
    int64_t out = 0;
    JSValue res = JS_Call(ctx, fn, JS_UNDEFINED, argc, argv);
    for (int i = 0; i < argc; i++) JS_FreeValue(ctx, argv[i]);
    JS_FreeValue(ctx, a); JS_FreeValue(ctx, fn);
    if (!JS_IsException(res)) {
        if (isNum) {           /* f64 ABI → box */
            double d = 0; JS_ToFloat64(ctx, &d, res);
            uint64_t bits; memcpy(&bits, &d, 8);
            out = (int64_t)bits;
        } else out = qz_ret(ctx, res);
        JS_FreeValue(ctx, res);
    } else {
        JS_FreeValue(ctx, res);
        JSValue ex = JS_GetException(ctx);
        if (!JS_IsException(ex)) qz_set_throw(ctx, ex); else JS_FreeValue(ctx, ex);
    }
    return out;
}

/* call_named_rest(nameId, a0..a3, ovf) → i64：命名函数 + 前缀 + 溢出实参。*/
__attribute__((export_name("call_named_rest")))
int64_t qz_guest_call_named_rest(int32_t id, int64_t restArr, int32_t n)
{
    /* 展开实参 + rest 收尾：实参已由 emitter 收进数组 → 走 call_named 的数组摊平路径。*/
    (void)n;
    return qz_guest_call_named(id, restArr, 0);
}

/* fn_value(nameId, arity, hasThis, isNum, slot) → i64：取命名函数作为值（用于赋值/作实参）。
 * slot > 0 是 in-module 产物共享 funcref 表的顶层函数蹦床槽：物化成可调用/可 new 的
 * JS 函数，回调经该槽回到 wasm；slot == 0 保留原宿主全局查找路径。 */
#define QZ_FNVAL_MAX 128
static struct {
    int32_t id;
    int32_t slot;
    int32_t hasThis;
    int32_t arity;
    void *fn_ptr;
} g_fnval_meta[QZ_FNVAL_MAX];
static int32_t g_fnval_n = 0;
static JSValue g_fnval_fn[QZ_FNVAL_MAX];

static void qz_fnval_clear(JSContext *ctx)
{
    for (int32_t i = 0; i < g_fnval_n; i++)
        JS_FreeValue(ctx, g_fnval_fn[i]);
    g_fnval_n = 0;
}

static JSValue qz_js_fnvalue_cb(JSContext *ctx, JSValueConst this_val, int argc,
                                JSValueConst *argv, int magic)
{
    if (magic < 0 || magic >= g_fnval_n) return JS_UNDEFINED;
    int32_t slot = g_fnval_meta[magic].slot;
    int32_t hasThis = g_fnval_meta[magic].hasThis;
    int32_t constructed = 0;
    JSValue obj = JS_UNDEFINED;
    if (JS_IsObject(this_val) && JS_VALUE_GET_PTR(this_val) == g_fnval_meta[magic].fn_ptr) {
        constructed = 1;
        JSValue fn = g_fnval_fn[magic];
        JSValue proto = JS_GetPropertyStr(ctx, fn, "prototype");
        obj = JS_NewObjectProto(ctx, JS_IsObject(proto) ? proto : JS_NULL);
        JS_FreeValue(ctx, proto);
    }
    int64_t a[4] = { QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE };
    int n = 0;
    if (hasThis) {
        if (constructed) a[n++] = qz_host_obj_handle(ctx, JS_DupValue(ctx, obj));
        else a[n++] = qz_inst_this_handle(ctx, this_val);
    }
    for (int i = 0; i < argc && n < 4; i++) a[n++] = qz_ret(ctx, argv[i]);
    int64_t r = slot > 0
        ? ((qz_lam_fn)(uintptr_t)(uint32_t)slot)(0, a[0], a[1], a[2], a[3], QZ_UNDEF_HANDLE)
        : QZ_UNDEF_HANDLE;
    JSValue ret = qz_tojs(ctx, r);
    if (constructed) {
        if (JS_IsObject(ret) && !JS_IsException(ret)) { JS_FreeValue(ctx, obj); return ret; }
        JS_FreeValue(ctx, ret);
        return obj;
    }
    return ret;
}

__attribute__((export_name("fn_value")))
int64_t qz_guest_fn_value(int32_t id, int32_t arity, int32_t hasThis, int32_t isNum,
                          int32_t slot)
{
    (void)isNum;
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    if (slot > 0) {
        for (int32_t i = 0; i < g_fnval_n; i++) {
            if (g_fnval_meta[i].id == id && g_fnval_meta[i].slot == slot) {
                JSValue fn = JS_DupValue(ctx, g_fnval_fn[i]);
                return qz_host_obj_handle(ctx, fn);
            }
        }
        size_t nlen = 0;
        const char *nm = qz_str_by_id(id, &nlen);
        char name[128];
        if (!nm || nlen >= 127) name[0] = '\0';
        else { memcpy(name, nm, nlen); name[nlen] = '\0'; }
        int32_t mi = g_fnval_n;
        if (mi >= QZ_FNVAL_MAX) {
            qz_set_throw(ctx, JS_NewString(ctx, "fn_value: too many top-level function values"));
            return 0;
        }
        JSCFunctionType ft;
        ft.generic_magic = qz_js_fnvalue_cb;
        JSValue fn = JS_NewCFunction2(ctx, ft.generic, name, arity, JS_CFUNC_generic_magic, mi);
        if (!JS_IsFunction(ctx, fn) || JS_IsException(fn)) {
            return 0;
        }
        JS_SetConstructorBit(ctx, fn, true);
        JSValue proto = JS_NewObject(ctx);
        JS_DefinePropertyValueStr(ctx, fn, "prototype", JS_DupValue(ctx, proto), JS_PROP_WRITABLE);
        JS_DefinePropertyValueStr(ctx, proto, "constructor", JS_DupValue(ctx, fn),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        g_fnval_meta[mi].id = id;
        g_fnval_meta[mi].slot = slot;
        g_fnval_meta[mi].hasThis = hasThis ? 1 : 0;
        g_fnval_meta[mi].arity = arity;
        g_fnval_meta[mi].fn_ptr = (void *)JS_VALUE_GET_PTR(fn);
        g_fnval_fn[mi] = JS_DupValue(ctx, fn);
        g_fnval_n = mi + 1;
        JS_FreeValue(ctx, proto);
        return qz_host_obj_handle(ctx, fn);
    }
    size_t nlen = 0;
    const char *nm = qz_str_by_id(id, &nlen);
    if (!nm || nlen >= 128) return 0;
    char name[128];
    memcpy(name, nm, nlen); name[nlen] = '\0';
    JSValue fn = qz_global_path(ctx, name);
    if (!JS_IsFunction(ctx, fn)) {
        JS_FreeValue(ctx, fn);
        /* 顶层 wasm 函数不是 JS 全局：无法物化成函数值。响亮报错，调用方可退 interp。 */
        qz_set_throw(ctx, JS_NewString(ctx,
            "fn_value: function value of a wasm function is unsupported; mark the caller interp"));
        return 0;
    }
    int64_t out = qz_ret(ctx, fn);
    JS_FreeValue(ctx, fn);
    return out;
}

/* method_spread(recv, nameId, argsArr) → i64：实参数组摊平后走 method_call。
 * 直接调 JS 方法会绕过 method_call 的全部语义：闭包回调无法从 JS 回调 wasm
 * （map/filter/reduce 静默得 0）、类方法/POJO 方法不派发、变异方法不回写。
 * 故这里只做摊平：前 4 个实参进槽位，其余进 ovf，并把实参个数编码进 mid。*/
__attribute__((export_name("method_spread")))
int64_t qz_guest_method_spread(int64_t recv, int32_t mid, int64_t arr)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    const int64_t undef = (int64_t)((uint64_t)0x7FF9 << 48);
    int64_t a0 = undef, a1 = undef, a2 = undef, a3 = undef, ovf = undef;
    int64_t argsH = 0;
    int32_t len = 0;
    /* 直接按 wasm 数组布局读原始 tagged 元素：经 JS 物化会把闭包回调变成
     * undefined（C 侧无法把 wasm 闭包包成 JSFunction），map/reduce 等就静默丢回调。 */
    if (((uint64_t)arr >> 48) == 0x7FFB) {
        argsH = arr;
        uint32_t ao = (uint32_t)((uint64_t)arr & 0xFFFFFFFFu);
        int32_t dataOff = 0;
        memcpy(&len, (const void *)(uintptr_t)ao, 4);
        memcpy(&dataOff, (const void *)(uintptr_t)(ao + 8), 4);
        int64_t *slots[4] = { &a0, &a1, &a2, &a3 };
        for (int32_t i = 0; i < 4 && i < len; i++)
            memcpy(slots[i], (const void *)(uintptr_t)((uint32_t)dataOff + (uint32_t)i * 8u), 8);
        if (len > 3) {   /* ovf[0] = 实参 3（已在 a3），与 method_call 约定一致 */
            int32_t on = len - 3;
            void *hdr = malloc(16);
            void *data = malloc((size_t)on * 8);
            if (hdr && data) {
                int32_t cap = on;
                memcpy(hdr, &on, 4);
                memcpy((char *)hdr + 4, &cap, 4);
                int32_t doff = (int32_t)(uintptr_t)data;
                memcpy((char *)hdr + 8, &doff, 4);
                int32_t z = 0; memcpy((char *)hdr + 12, &z, 4);
                memcpy(data, (const void *)(uintptr_t)((uint32_t)dataOff + 24u), (size_t)on * 8u);
                ovf = ((int64_t)0x7FFB << 48) | (int64_t)(uintptr_t)hdr;
            } else { free(hdr); free(data); }
        }
    } else {
        /* 非 wasm 数组（如 spread_into 物化出的宿主 JS 数组句柄）：经 JS 物化读。
         * 闭包在这一步之前就已丢失（spread_into 的 C 实现物化了数组），无从补救。 */
        JSValue a = qz_tojs(ctx, arr);
        if (JS_IsArray(a)) {
            argsH = qz_new_arr_from_js(ctx, a);
            JSValue lv = JS_GetPropertyStr(ctx, a, "length");
            double f = 0; JS_ToFloat64(ctx, &f, lv); JS_FreeValue(ctx, lv);
            len = (int32_t)f;
            int64_t *slots[4] = { &a0, &a1, &a2, &a3 };
            for (int32_t i = 0; i < 4 && i < len; i++) {
                JSValue v = JS_GetPropertyUint32(ctx, a, (uint32_t)i);
                *slots[i] = qz_ret(ctx, v);
                JS_FreeValue(ctx, v);
            }
            if (len > 3) {
                JSValue ov = JS_NewArray(ctx);
                for (int32_t i = 3; i < len; i++) {
                    JSValue v = JS_GetPropertyUint32(ctx, a, (uint32_t)i);
                    JS_SetPropertyUint32(ctx, ov, (uint32_t)(i - 3), v);
                    JS_FreeValue(ctx, v);
                }
                ovf = qz_new_arr_from_js(ctx, ov);
                JS_FreeValue(ctx, ov);
            }
        }
        JS_FreeValue(ctx, a);
    }
    int32_t enc = (len > 4 ? 4 : len) + 1;
    int64_t prevArgs = g_method_args;
    g_method_args = argsH;
    int64_t r = qz_guest_method_call(recv, mid | (enc << 24), a0, a1, a2, a3, ovf);
    g_method_args = prevArgs;
    return r;
}

/* builtin_spread(nameId, argsArr) → i64：内建函数 + 实参数组摊平。*/
__attribute__((export_name("builtin_spread")))
int64_t qz_guest_builtin_spread(int32_t id, int64_t arr)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    size_t nlen = 0;
    const char *nm = qz_str_by_id(id, &nlen);
    if (!nm || nlen >= 128) return 0;
    char name[128];
    memcpy(name, nm, nlen); name[nlen] = '\0';
    if (!strcmp(name, "Object.assign") && ((uint64_t)arr >> 48) == 0x7FFB) {
        uint32_t ao = (uint32_t)((uint64_t)arr & 0xFFFFFFFFu);
        int32_t len = 0, dataOff = 0;
        memcpy(&len, (const void *)(uintptr_t)ao, 4);
        memcpy(&dataOff, (const void *)(uintptr_t)(ao + 8), 4);
        if (len >= 1) {
            int64_t dst = 0;
            memcpy(&dst, (const void *)(uintptr_t)(uint32_t)dataOff, 8);
            uint32_t doff = 0;
            if (qz_mem_block_of(dst, &doff)) {
                for (int32_t i = 1; i < len; i++) {
                    int64_t src = 0;
                    memcpy(&src, (const void *)(uintptr_t)((uint32_t)dataOff + (uint32_t)i * 8u), 8);
                    qz_guest_obj_merge(dst, src);
                }
                return dst;
            }
        }
    }
    JSValue fn = qz_builtin_lookup(ctx, name);
    if (!JS_IsFunction(ctx, fn)) { JS_FreeValue(ctx, fn); return 0; }
    JSValue a = qz_tojs(ctx, arr);
    JSValue argv[16]; int argc = 0;
    if (JS_IsArray(a)) {
        JSValue lv = JS_GetPropertyStr(ctx, a, "length");
        double f = 0; JS_ToFloat64(ctx, &f, lv); JS_FreeValue(ctx, lv);
        uint32_t len = (uint32_t)f;
        for (uint32_t i = 0; i < len && argc < 16; i++) argv[argc++] = JS_GetPropertyUint32(ctx, a, i);
    }
    int64_t out = 0;
    JSValue res = JS_Call(ctx, fn, JS_UNDEFINED, argc, argv);
    for (int i = 0; i < argc; i++) JS_FreeValue(ctx, argv[i]);
    JS_FreeValue(ctx, a); JS_FreeValue(ctx, fn);
    if (!JS_IsException(res)) { out = qz_ret(ctx, res); JS_FreeValue(ctx, res); }
    else {
        JS_FreeValue(ctx, res);
        JSValue ex = JS_GetException(ctx);
        if (!JS_IsException(ex)) qz_set_throw(ctx, ex); else JS_FreeValue(ctx, ex);
    }
    return out;
}

/* arr_apply(recv, mid, argsArr) → i64：变参数组方法（push/unshift/splice/concat）。
 * 契约与 method_spread 同形：接收者 + 方法名 id + 全量实参数组。此前 C 侧实现成
 * (id, arr, ovf) 调命名函数——签名与契约不符，任何用到它的产物在 in-module 档
 * 直接 LinkError；语义也不是「对接收者应用方法」。摊平后复用 method_spread/method_call。*/
__attribute__((export_name("arr_apply")))
int64_t qz_guest_arr_apply(int64_t recv, int32_t mid, int64_t arr)
{
    return qz_guest_method_spread(recv, mid, arr);
}

/* ── M6b: 类元数据族（class_value / new_dynamic / super_method / super_ctor /
 *   instanceof_dyn / brand_check / static_get / static_get_dyn / static_set /
 *   statics_ready / statics_has / statics_mark / obj_accessor /
 *   object_set_method / object_set_method_key） ───────────────────────────
 * 共同前置：emitter 把 classMeta 序列化进共享内存 + 宿主经 __set_clsmeta 注入；
 * 类方法（含 ctor/static/getter/setter）已蹦床化进同一张 funcref 表。*/

/* class_value(clsId) → i64：返回类值（句柄 0x7FFE|clsId）。供 instanceof_dyn 等。*/
__attribute__((export_name("class_value")))
int64_t qz_guest_class_value(int32_t clsId)
{
    if (clsId < 0) return 0;
    /* 类值本身不需要在内存里建对象，只在句柄高位编码 clsId；C 侧按此回查 classMeta。*/
    return (int64_t)((uint64_t)0x7FFE << 48 | (uint32_t)clsId);
}

__attribute__((export_name("is_clsvalue")))
int32_t qz_guest_is_clsvalue(int64_t v)
{
    return qz_clsvalue_of(v) >= 0 ? 1 : 0;
}

/* class_value_dyn(clsId, baseObj) → i64：动态父类（extends 一个运行时值）。
 * baseObj 是类值句柄(0x7FFE|baseClsId) → 记录运行时父链到 classMeta 的 parent 槽，
 * 让 method_call/super_method 的继承链查找能覆盖动态父类。*/
__attribute__((export_name("class_value_dyn")))
int64_t qz_guest_class_value_dyn(int32_t clsId, int64_t baseObj)
{
    uint64_t bu = (uint64_t)baseObj;
    uint16_t btag = (uint16_t)(bu >> 48);
    if (btag == 0x7FFD || btag == 0x7FF9) {
        /* extends 宿主内建（`class M extends 运行时值` 且值是 Map/Date/…）：
         * 本档（in-module C）无宿主镜像承载 → 此前静默 0（实例成空壳、
         * m.set 无声失败）。loud：设可捕获 TypeError，与「未实现必须报错」
         * 的登记语义一致（宿主档 JS 镜像属另一工程项）。*/
        JSContext *cx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
        if (cx) {
            JSValue e = JS_NewTypeError(cx, "in-module: extends 宿主内建类未实现（需宿主镜像承载）");
            qz_set_throw(cx, e);
        }
        return ((int64_t)0x7FF9 << 48);
    }
    if (btag != 0x7FFE) return 0;   /* 父类值不是类对象 */
    int32_t baseClsId = (int32_t)(bu & 0xFFFFFFFFu);
    /* 就地改写 parent 字段（parent 在 off+4）。**必须**就地：紧随其后的
     * super() 调用按 clsId 查 classMeta 找父构造器，返回克隆 id 会让
     * `super_ctor(clsId,…)` 查不到父链。
     * 幂等前提：声明式类的链接只走一次（emitter 的 statics guard 保证）；
     * 工厂每次求值走的是 class_expr_value（克隆出独立 clsId），不共用此路径。*/
    uint32_t off = qz_clsmeta_item_off(clsId);
    if (off) memcpy((void *)(uintptr_t)(off + 4), &baseClsId, 4);
    return qz_guest_class_value(clsId);
}

/* new_dynamic(clsId, a0..a3, ovf) → i64：实例化用户类。*/
__attribute__((export_name("new_dynamic")))
int64_t qz_guest_new_dynamic(int64_t clsVal, int64_t a0, int64_t a1, int64_t a2,
                             int64_t a3)
{
    /* 类值是句柄 0x7FFE|clsId（class_value/class_expr_value 的产物）。
     * 但 `new f()` 的 f 也可能是普通函数（闭包值 0x7FFF / 宿主函数 0x7FF9）——
     * JS 语义下按 Function.prototype 构造：建普通对象、原型取 f.prototype、
     * 以 self 调用 f。原实现只认 0x7FFE → 这类动态构造静默返回 0。*/
    uint64_t cu = (uint64_t)clsVal;
    uint16_t ctag = (uint16_t)(cu >> 48);
    if (ctag == 0x7FFF || ctag == 0x7FF9) {
        JSContext *cx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
        if (!cx) return 0;
        /* 闭包值走物化函数（qz_tojs 的 0x7FFF 分支已带缓存），
         * 这样 f.prototype 上的属性（ctor.prototype.m = …）对构造出的实例可见。*/
        JSValue fn = qz_tojs(cx, clsVal);
        if (!JS_IsFunction(cx, fn)) {
            JS_FreeValue(cx, fn);
            qz_set_throw(cx, JS_NewTypeError(cx, "new: target is not a constructor"));
            return (int64_t)((uint64_t)0x7FF9 << 48);
        }
        JSValue proto = JS_GetPropertyStr(cx, fn, "prototype");
        JSValue obj = JS_NewObjectProto(cx, JS_IsObject(proto) ? proto : JS_NULL);
        JS_FreeValue(cx, proto);
        JSValue argv[4];
        int argc = qz_collect_args(cx, argv, 4, qz_tojs(cx, a0), qz_tojs(cx, a1),
                                   qz_tojs(cx, a2), qz_tojs(cx, a3), JS_UNDEFINED, -1);
        int64_t selfH = qz_ret(cx, JS_DupValue(cx, obj));
        JSValue res = JS_Call(cx, fn, obj, argc, argv);
        for (int i = 0; i < argc; i++) JS_FreeValue(cx, argv[i]);
        if (JS_IsException(res)) {
            JSValue ex = JS_GetException(cx);
            if (!JS_IsException(ex)) qz_set_throw(cx, ex); else JS_FreeValue(cx, ex);
            JS_FreeValue(cx, obj); JS_FreeValue(cx, fn);
            return (int64_t)((uint64_t)0x7FF9 << 48);
        }
        JS_FreeValue(cx, res);
        JS_FreeValue(cx, obj); JS_FreeValue(cx, fn);
        return selfH;
    }
    if (ctag == 0x7FFD) {   /* 宿主函数（内建类/宿主档返回的函数句柄）：Reflect.construct 语义 */
        JSContext *cx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
        if (!cx) return 0;
        JSValue fn = qz_tojs(cx, clsVal);
        if (!JS_IsFunction(cx, fn)) {
            JS_FreeValue(cx, fn);
            qz_set_throw(cx, JS_NewTypeError(cx, "new: target is not a constructor"));
            return (int64_t)((uint64_t)0x7FF9 << 48);
        }
        JSValue argv[4];
        int argc = qz_collect_args(cx, argv, 4, qz_tojs(cx, a0), qz_tojs(cx, a1),
                                   qz_tojs(cx, a2), qz_tojs(cx, a3), JS_UNDEFINED, -1);
        JSValue res = JS_CallConstructor(cx, fn, argc, argv);
        for (int i = 0; i < argc; i++) JS_FreeValue(cx, argv[i]);
        JS_FreeValue(cx, fn);
        if (JS_IsException(res)) {
            JS_FreeValue(cx, res);
            JSValue ex = JS_GetException(cx);
            if (!JS_IsException(ex)) qz_set_throw(cx, ex);
            else JS_FreeValue(cx, ex);
            return ((int64_t)0x7FF9 << 48);
        }
        int64_t out = qz_host_obj_handle(cx, res);
        return out;
    }
    if (ctag != 0x7FFE) {
        JSContext *cx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
        if (cx) qz_set_throw(cx, JS_NewTypeError(cx, "new: target is not a constructor"));
        return (int64_t)((uint64_t)0x7FF9 << 48);
    }
    int32_t clsId = (int32_t)(cu & 0xFFFFFFFFu);
    uint32_t off = qz_clsmeta_item_off(clsId);
    if (!off) return 0;
    const unsigned char *p = (const unsigned char *)(uintptr_t)off;
    int32_t instSize, ctorSlot;
    memcpy(&instSize, p + 8, 4);
    memcpy(&ctorSlot, p + 12, 4);
    if (instSize < 16) instSize = 16;

    /* 实例内存布局必须与 emitter 内联分配**逐字节一致**，否则字段读
     * （内联 i64Load(off+foff)）取到错位数据：
     *   [0]=clsId(i32)  [4]=size(i32)  [8, size) 槽全写 undefined 句柄
     *   句柄 = 0x7FFE | offset（专用 tag，与 POJO 0x7FF9 区分）。
     * bump arena 是产物模块的 global，C 侧不可达 → 用本模块堆；实例不回收
     * （与 bump 语义一致）。*/
    unsigned char *inst = (unsigned char *)calloc(1, (size_t)instSize);
    if (!inst) return 0;
    memcpy(inst, &clsId, 4);
    memcpy(inst + 4, &instSize, 4);
    for (int32_t k = 8; k + 8 <= instSize; k += 8) {
        int64_t undef = (int64_t)((uint64_t)0x7FF9 << 48);   /* undefined 句柄 */
        memcpy(inst + k, &undef, 8);
    }
    int64_t selfH = (int64_t)(((uint64_t)0x7FFE << 48) | (uint32_t)(uintptr_t)inst);
    if (ctorSlot >= 0) {
        qz_cls_fn f = (qz_cls_fn)(uintptr_t)(uint32_t)ctorSlot;
        f(selfH, a0, a1, a2, a3);      /* 返回值即 self（构造器语义） */
    }
    return selfH;
}

/* new_builtin(nameId, n, a0..a3, ovf) → i64：内建类构造（Reflect.construct 语义）。
 * 与 builtin 分开的理由：① construct 与 call 必须在 ABI 上可分（Map/Set/WeakMap/
 * WeakSet/Proxy 无 [[Call]]，普通调用要 TypeError）；② 需要 n —— 未用的槽位也是
 * undefined 句柄，而 new Array(undefined) 与 new Array() 语义不同，只能按 n 判定
 * 「已提供」。n<0：展开实参（new Date(...xs)），未提供槽即 undefined 句柄 → 丢弃。*/
__attribute__((export_name("new_builtin")))
int64_t qz_guest_new_builtin(int32_t id, int32_t n, int64_t a0, int64_t a1,
                             int64_t a2, int64_t a3, int64_t ovf)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    size_t nlen = 0;
    const char *nm = qz_str_by_id(id, &nlen);
    if (!nm || nlen >= 128) return 0;
    char name[128];
    memcpy(name, nm, nlen); name[nlen] = '\0';
    JSValue fn = qz_builtin_lookup(ctx, name);
    if (JS_IsException(fn)) { JS_FreeValue(ctx, fn); return ((int64_t)0x7FF9 << 48); }
    if (!JS_IsFunction(ctx, fn)) {
        JS_FreeValue(ctx, fn);
        qz_set_throw(ctx, JS_NewTypeError(ctx, "Constructor %s requires 'new'", name));
        return ((int64_t)0x7FF9 << 48);
    }
    JSValue sv[4] = { qz_tojs(ctx, a0), qz_tojs(ctx, a1), qz_tojs(ctx, a2), qz_tojs(ctx, a3) };
    JSValue argv[16]; int argc = 0;
    for (int i = 0; i < 4; i++) {
        int keep = (n < 0) ? !JS_IsUndefined(sv[i]) : (n > i);
        if (keep && argc < 16) argv[argc++] = sv[i];
        else JS_FreeValue(ctx, sv[i]);
    }
    if (n > 4) {   /* 溢出实参：ovf[0] = 实参 3（已在 a3），故从 1 起 */
        JSValue o = qz_tojs(ctx, ovf);
        if (JS_IsArray(o)) {
            JSValue lv = JS_GetPropertyStr(ctx, o, "length");
            double f = 0; JS_ToFloat64(ctx, &f, lv); JS_FreeValue(ctx, lv);
            uint32_t len = (uint32_t)f;
            for (uint32_t i = 1; i < len && argc < 16 && argc < n; i++)
                argv[argc++] = JS_GetPropertyUint32(ctx, o, i);
        }
        JS_FreeValue(ctx, o);
    }
    JSValue res = JS_CallConstructor(ctx, fn, argc, argv);
    for (int i = 0; i < argc; i++) JS_FreeValue(ctx, argv[i]);
    JS_FreeValue(ctx, fn);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, res);
        JSValue ex = JS_GetException(ctx);
        if (!JS_IsException(ex)) qz_set_throw(ctx, ex);
        else JS_FreeValue(ctx, ex);
        return ((int64_t)0x7FF9 << 48);
    }
    return qz_host_obj_handle(ctx, res);   /* 取所有权，勿再 free */
}
/* new_builtin_sub(clsId, parentNameId, n, a0..a3, ovf) → i64：用户类 extends 内建
 * （合成 ctor）→ 宿主真内建实例（proto 链含内建原型，继承方法原生可用）+ __qzClsId
 * 标记（instanceof/method_call 据此沿 classMeta 查本类链）。字段默认值由 emitter 在其后
 * 调 __m_<C> ctor 完成（object_set 写宿主属性）。免 clsmeta 格式扩展：所需信息全由实参给。*/
__attribute__((export_name("new_builtin_sub")))
int64_t qz_guest_new_builtin_sub(int32_t clsId, int32_t parentNameId, int32_t n,
                                 int64_t a0, int64_t a1, int64_t a2, int64_t a3, int64_t ovf)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    size_t nlen = 0;
    const char *nm = qz_str_by_id(parentNameId, &nlen);
    if (!nm || nlen >= 128) return 0;
    char name[128];
    memcpy(name, nm, nlen); name[nlen] = '\0';
    JSValue fn = qz_builtin_lookup(ctx, name);
    if (JS_IsException(fn)) { JS_FreeValue(ctx, fn); return ((int64_t)0x7FF9 << 48); }
    if (!JS_IsFunction(ctx, fn)) {
        JS_FreeValue(ctx, fn);
        qz_set_throw(ctx, JS_NewTypeError(ctx, "Constructor %s requires 'new'", name));
        return ((int64_t)0x7FF9 << 48);
    }
    JSValue sv[4] = { qz_tojs(ctx, a0), qz_tojs(ctx, a1), qz_tojs(ctx, a2), qz_tojs(ctx, a3) };
    JSValue argv[16]; int argc = 0;
    for (int i = 0; i < 4; i++) {
        int keep = (n < 0) ? !JS_IsUndefined(sv[i]) : (n > i);
        if (keep && argc < 16) argv[argc++] = sv[i];
        else JS_FreeValue(ctx, sv[i]);
    }
    if (n > 4) {   /* 溢出实参：ovf[0] = 实参 3（已在 a3），故从 1 起 */
        JSValue o = qz_tojs(ctx, ovf);
        if (JS_IsArray(o)) {
            JSValue lv = JS_GetPropertyStr(ctx, o, "length");
            double f = 0; JS_ToFloat64(ctx, &f, lv); JS_FreeValue(ctx, lv);
            uint32_t len = (uint32_t)f;
            for (uint32_t i = 1; i < len && argc < 16 && argc < n; i++)
                argv[argc++] = JS_GetPropertyUint32(ctx, o, i);
        }
        JS_FreeValue(ctx, o);
    }
    JSValue res = JS_CallConstructor(ctx, fn, argc, argv);
    for (int i = 0; i < argc; i++) JS_FreeValue(ctx, argv[i]);
    JS_FreeValue(ctx, fn);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, res);
        JSValue ex = JS_GetException(ctx);
        if (!JS_IsException(ex)) qz_set_throw(ctx, ex);
        else JS_FreeValue(ctx, ex);
        return ((int64_t)0x7FF9 << 48);
    }
    /* 标记 clsId：instanceof_op/instanceof_dyn/method_call 在宿主对象上据此查 classMeta。*/
    JS_SetPropertyStr(ctx, res, "__qzClsId", JS_NewInt32(ctx, clsId));
    return qz_host_obj_handle(ctx, res);   /* 取所有权，勿再 free */
}

/* super_method(recv, mid, a0..a3, ovf) → i64：调父类方法。*/
__attribute__((export_name("super_method")))
int64_t qz_guest_super_method(int64_t recv, int32_t mid, int64_t a0, int64_t a1,
                              int64_t a2, int64_t a3, int64_t ovf)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    /* recv 是实例句柄 0x7FFE|off；off 处 [0]=clsId。父类 clsId 从 classMeta 取。*/
    uint64_t u = (uint64_t)recv;
    if ((uint16_t)(u >> 48) != 0x7FFE) {
        /* 宿主对象：super 走 JS 原型链 */
        JSValue r = qz_tojs(ctx, recv);
        size_t nlen = 0; const char *mn = qz_str_by_id(mid, &nlen);
        if (!mn) return 0;
        char nm[64]; if (nlen >= 64) return 0; memcpy(nm, mn, nlen); nm[nlen] = '\0';
        JSValue proto = JS_GetPrototype(ctx, r);
        JSValue fn = JS_GetPropertyStr(ctx, proto, nm);
        JS_FreeValue(ctx, proto);
        int64_t out = 0;
        if (JS_IsFunction(ctx, fn)) {
            JSValue argv[16];
            int argc = qz_collect_args(ctx, argv, 16, qz_tojs(ctx, a0), qz_tojs(ctx, a1),
                                       qz_tojs(ctx, a2), qz_tojs(ctx, a3), qz_tojs(ctx, ovf), -1);
            JSValue res = JS_Call(ctx, fn, r, argc, argv);
            for (int i = 0; i < argc; i++) JS_FreeValue(ctx, argv[i]);
            if (!JS_IsException(res)) { out = qz_ret(ctx, res); JS_FreeValue(ctx, res); }
            else {
                JS_FreeValue(ctx, res);
                JSValue ex = JS_GetException(ctx);
                if (!JS_IsException(ex)) qz_set_throw(ctx, ex); else JS_FreeValue(ctx, ex);
            }
        }
        JS_FreeValue(ctx, fn); JS_FreeValue(ctx, r);
        return out;
    }
    /* 用户类实例：从对象内存读 clsId，跳到父类的 method 槽 */
    uint32_t off = (uint32_t)(u & 0xFFFFFFFFu);
    int32_t selfCls; memcpy(&selfCls, (const unsigned char *)(uintptr_t)off, 4);
    uint32_t metaOff = qz_clsmeta_item_off(selfCls);
    if (!metaOff) return 0;
    int32_t parent; memcpy(&parent, (const unsigned char *)(uintptr_t)metaOff + 4, 4);
    if (parent < 0) return 0;
    int32_t n; int32_t slot = qz_clsmeta_method_chain(parent, mid, &n, NULL);
    if (!slot) return 0;
    qz_cls_fn f = (qz_cls_fn)(uintptr_t)(uint32_t)slot;
    return f(recv, a0, a1, a2, a3);
}

/* super_method_dyn(recv, homeClsId, mid, a0..a3) → i64：动态父类的 super.m()。
 * home 类是类表达式/动态 extends 的合成类；运行时父链由 class_value_dyn 就地改写
 * （或 class_expr_value 克隆的 parent=原类）→ 从 home 的 parent 起沿 classMeta 查方法。*/
__attribute__((export_name("super_method_dyn")))
int64_t qz_guest_super_method_dyn(int64_t recv, int32_t homeClsId, int32_t mid,
                                  int64_t a0, int64_t a1, int64_t a2, int64_t a3)
{
    uint64_t u = (uint64_t)recv;
    if ((uint16_t)(u >> 48) != 0x7FFE) return 0;
    uint32_t off = qz_clsmeta_item_off(homeClsId);
    if (!off) return 0;
    int32_t parent; memcpy(&parent, (const unsigned char *)(uintptr_t)off + 4, 4);
    if (parent < 0) return 0;
    int32_t n; int32_t slot = qz_clsmeta_method_chain(parent, mid, &n, NULL);
    if (!slot) return 0;
    qz_cls_fn f = (qz_cls_fn)(uintptr_t)(uint32_t)slot;
    return f(recv, a0, a1, a2, a3);
}

/* super_prop_get_dyn(recv, homeClsId, mid) → i64：动态父类 super.v 读取。
 * 沿 home 的运行时父链：getter 直调；普通方法作值 loud；数据字段不在原型上 → undefined。*/
__attribute__((export_name("super_prop_get_dyn")))
int64_t qz_guest_super_prop_get_dyn(int64_t recv, int32_t homeClsId, int32_t keyId)
{
    JSContext *ctx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
    if (!ctx) return QZ_UNDEF_HANDLE;
    uint64_t u = (uint64_t)recv;
    if ((uint16_t)(u >> 48) != 0x7FFE) {
        qz_set_throw(ctx, JS_NewTypeError(ctx, "super_prop_get_dyn: 接收者不是类实例"));
        return QZ_UNDEF_HANDLE;
    }
    uint32_t hoff = qz_clsmeta_item_off(homeClsId);
    if (!hoff) {
        qz_set_throw(ctx, JS_NewTypeError(ctx, "super_prop_get_dyn: home 类不存在"));
        return QZ_UNDEF_HANDLE;
    }
    int32_t cur; memcpy(&cur, (const unsigned char *)(uintptr_t)hoff + 4, 4);
    int32_t guard = 0;
    while (cur >= 0 && guard++ < 64) {
        int32_t gslot = qz_clsmeta_accessor_slot(cur, keyId, 0);
        if (gslot > 0) {
            qz_cls_fn f = (qz_cls_fn)(uintptr_t)(uint32_t)gslot;
            return f(recv, QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE);
        }
        if (qz_clsmeta_method_slot(cur, keyId, NULL)) {
            qz_set_throw(ctx, JS_NewTypeError(ctx, "super 属性读取命中普通方法值，本实现不支持物化"));
            return QZ_UNDEF_HANDLE;
        }
        uint32_t off = qz_clsmeta_item_off(cur);
        if (!off) break;
        memcpy(&cur, (const unsigned char *)(uintptr_t)off + 4, 4);
    }
    return QZ_UNDEF_HANDLE;
}

/* super_prop_set_dyn(recv, homeClsId, mid, value)：动态父类 super.v = value。
 * 父链 setter 直调；无 setter → 在接收者实例上写自有字段（JS [[Set]] 数据语义）。*/
__attribute__((export_name("super_prop_set_dyn")))
void qz_guest_super_prop_set_dyn(int64_t recv, int32_t homeClsId, int32_t keyId, int64_t val)
{
    JSContext *ctx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
    uint64_t u = (uint64_t)recv;
    if (!ctx) return;
    if ((uint16_t)(u >> 48) != 0x7FFE) {
        qz_set_throw(ctx, JS_NewTypeError(ctx, "super_prop_set_dyn: 接收者不是类实例"));
        return;
    }
    uint32_t hoff = qz_clsmeta_item_off(homeClsId);
    if (!hoff) {
        qz_set_throw(ctx, JS_NewTypeError(ctx, "super_prop_set_dyn: home 类不存在"));
        return;
    }
    int32_t cur; memcpy(&cur, (const unsigned char *)(uintptr_t)hoff + 4, 4);
    int32_t guard = 0;
    while (cur >= 0 && guard++ < 64) {
        int32_t sslot = qz_clsmeta_accessor_slot(cur, keyId, 1);
        if (sslot > 0) {
            qz_cls_invoke_setter(ctx, sslot, recv, val);
            return;
        }
        uint32_t off = qz_clsmeta_item_off(cur);
        if (!off) break;
        memcpy(&cur, (const unsigned char *)(uintptr_t)off + 4, 4);
    }
    int32_t fi = qz_field_index(keyId);
    if (fi >= 0) {
        uint32_t inst = (uint32_t)(u & 0xFFFFFFFFu);
        int32_t sz = 0;
        if (inst >= 8) memcpy(&sz, (const void *)(uintptr_t)(inst + 4), 4);
        uint32_t foff = (uint32_t)(fi + 1) * 8;
        if (inst >= 8 && foff + 8 <= (uint32_t)sz) {
            memcpy((void *)(uintptr_t)(inst + foff), &val, 8);
            return;
        }
    }
}

/* method_value(ownerClsId, mid) → i64：父类实例方法作值（未绑定 this）。*/
__attribute__((export_name("method_value")))
int64_t qz_guest_method_value(int32_t ownerClsId, int32_t mid)
{
    JSContext *ctx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
    if (!ctx) return QZ_UNDEF_HANDLE;
    int32_t slot = qz_clsmeta_method_slot(ownerClsId, mid, NULL);
    if (!slot) {
        qz_set_throw(ctx, JS_NewTypeError(ctx, "super 父类方法不存在"));
        return QZ_UNDEF_HANDLE;
    }
    int32_t n = 0, rest = 0;
    if (!qz_clsmeta_method_info(ownerClsId, mid, &n, &rest)) {
        qz_set_throw(ctx, JS_NewTypeError(ctx, "super 父类方法不存在"));
        return QZ_UNDEF_HANDLE;
    }
    JSValue fn = qz_cls_inst_method_fn(ctx, ownerClsId, slot, n, rest, 0);
    return qz_host_obj_handle(ctx, fn);
}

/* class_add_method_dyn(classVal, nameVal, synthId)：把运行期计算属性名绑定到
 * clone 自有的合成方法槽（classExpr/method 创建点注册；容器类静态/实例均可）。*/
__attribute__((export_name("class_add_method_dyn")))
void qz_guest_class_add_method_dyn(int64_t classVal, int64_t nameVal, int32_t synthId)
{
    JSContext *ctx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
    if (!ctx) return;
    uint64_t u = (uint64_t)classVal;
    if ((uint16_t)(u >> 48) != 0x7FFE) {
        qz_set_throw(ctx, JS_NewTypeError(ctx, "class_add_method_dyn: 接收者不是类值"));
        return;
    }
    int32_t clsId = (int32_t)(u & 0xFFFFFFFFu);
    if (!qz_clsmeta_item_off(clsId)) {
        qz_set_throw(ctx, JS_NewTypeError(ctx, "class_add_method_dyn: 类不存在"));
        return;
    }
    if (g_dynmeths_n >= QZ_DYNMETH_CAP) {
        qz_set_throw(ctx, JS_NewTypeError(ctx, "class_add_method_dyn: 动态方法别名表已满"));
        return;
    }
    int32_t n = 0, rest = 0, slot = 0;
    int8_t isStatic = 0;
    slot = qz_clsmeta_method_slot(clsId, synthId, &n);
    if (slot) {
        qz_clsmeta_method_info(clsId, synthId, &n, &rest);
    } else {
        slot = qz_clsmeta_static_slot(clsId, synthId, &n);
        if (slot) isStatic = 1;
    }
    if (!slot) {
        qz_set_throw(ctx, JS_NewTypeError(ctx, "class_add_method_dyn: 合成方法不存在"));
        return;
    }
    JSValue nv = qz_tojs(ctx, nameVal);
    size_t nlen = 0;
    const char *ns = JS_ToCStringLen(ctx, &nlen, nv);
    if (!ns) { JS_FreeValue(ctx, nv); return; }
    char *copy = (char *)malloc(nlen ? nlen : 1);
    if (!copy) { JS_FreeCString(ctx, ns); JS_FreeValue(ctx, nv); return; }
    if (nlen) memcpy(copy, ns, nlen);
    JS_FreeCString(ctx, ns);
    JS_FreeValue(ctx, nv);
    qz_dynmeth_t *d = &g_dynmeths[g_dynmeths_n++];
    d->clsId = clsId; d->slot = slot; d->n = n; d->rest = (int8_t)rest;
    d->isStatic = isStatic; d->name = copy; d->nlen = nlen;
}

/* super_ctor(clsId, self, a0..a3) → void：子类 ctor 调父类 ctor。*/
__attribute__((export_name("super_ctor")))
void qz_guest_super_ctor(int32_t clsId, int64_t self, int64_t a0, int64_t a1,
                         int64_t a2, int64_t a3)
{
    uint32_t off = qz_clsmeta_item_off(clsId);
    if (!off) return;
    int32_t parent; memcpy(&parent, (const unsigned char *)(uintptr_t)off + 4, 4);
    if (parent < 0) return;
    uint32_t poff = qz_clsmeta_item_off(parent);
    if (!poff) return;
    int32_t ctorSlot; memcpy(&ctorSlot, (const unsigned char *)(uintptr_t)poff + 12, 4);
    if (ctorSlot < 0) return;
    qz_cls_fn f = (qz_cls_fn)(uintptr_t)(uint32_t)ctorSlot;
    (void)f(self, a0, a1, a2, a3);
}

/* class_expr_value(clsId) → i64：类表达式作值求值（每次调用一个新类）。
 * JS 语义：`const C = class {...}` 每次求值产生独立类对象——clsId 必须唯一，
 * 否则 `new A() instanceof B` 会误判 true。故克隆原项为新动态类（parent=原类，
 * 方法槽共享），返回新 clsId 的类值句柄。*/
void qz_guest_static_set(int32_t clsId, int32_t nameStrId, int64_t val);
int64_t qz_guest_static_get(int32_t clsId, int32_t nameStrId);

__attribute__((export_name("class_expr_value")))
int64_t qz_guest_class_expr_value(int32_t clsId, int64_t env, int32_t envKey)
{
    int32_t nid = qz_clsmeta_clone(clsId);
    int32_t use = nid >= 0 ? nid : clsId;
    /* 捕获 env 挂到**克隆后的 clsId** 键下：工厂产出的多个类各持一份，
     * 按类名挂会串味（匿名类/同名工厂类 → A/B 共读同一 label）。*/
    if (env != 0) qz_guest_static_set(use, envKey, env);   /* env 已 +1（0=无捕获哨兵）*/
    return qz_guest_class_value(use);
}

/* class_env_get(self tagged, "@@qzEnv" strId) → 该类 env 索引（0=无）。
 * 按实例内存里的**运行时 clsId** 查 statics——克隆类因此各读各的捕获副本。*/
__attribute__((export_name("class_env_get")))
int64_t qz_guest_class_env_get(int64_t self, int32_t keyId)
{
    uint64_t u = (uint64_t)self;
    uint16_t tag = (uint16_t)(u >> 48);
    if (tag != 0x7FFE) return 0;
    uint32_t inst = (uint32_t)(u & 0xFFFFFFFFu);
    /* inst==0（无实例内存）时不得回落到 clsId 0 —— 那会静默读到 0 号类的 statics
     * （错值）。直接返回 0（无 env），与宿主档 classEnvGet 的 self 校验一致。 */
    if (!inst) return 0;
    int32_t clsId = 0;
    memcpy(&clsId, (const void *)(uintptr_t)inst, 4);
    return qz_guest_static_get(clsId, keyId);
}

/* class_env_get_static(self, "@@qzEnv" strId) → 静态方法（self 是**类值** 0x7FFE|clsId）
 * 捕获 env 的读取端。类值低 32 位即 clsId（无实例内存），直接查 statics[clsId|envKey]；
 * 与 class_env_get（实例方法，clsId 存于实例内存首 4 字节）对称。*/
__attribute__((export_name("class_env_get_static")))
int64_t qz_guest_class_env_get_static(int64_t self, int32_t keyId)
{
    uint64_t u = (uint64_t)self;
    if ((uint16_t)(u >> 48) != 0x7FFE) return 0;
    int32_t clsId = (int32_t)(u & 0xFFFFFFFFu);
    return qz_guest_static_get(clsId, keyId);
}

/* class_env_set(clsId, "@@qzEnv" strId, env)：类方法捕获 env 写 statics。
 * 与 class_env_get 对称——C 侧按 strId 键（statics[strings[clsId]][strings[key]]），
 * 与 static_get/set 同一空间；独立档按 clsId 字符串键。emitter 统一调本原语，
 * 两档各自内部键一致即可。*/
__attribute__((export_name("class_env_set")))
void qz_guest_class_env_set(int32_t clsId, int32_t keyId, int64_t env)
{
    qz_guest_static_set(clsId, keyId, env);
}

/* class_env_get_by_id(clsId, "@@qzEnv" strId) → statics[clsId|envKey]（按 clsId 直查，不经 self）。
 * 供子类 env 链接父类 env：_emitClassCaptureEnv 建子 env 时以父类 env 为 __parent。*/
__attribute__((export_name("class_env_get_by_id")))
int64_t qz_guest_class_env_get_by_id(int32_t clsId, int32_t keyId)
{
    return qz_guest_static_get(clsId, keyId);
}

/* class_env_parent_get(clsId, "@@qzEnv" strId) → 沿继承链查父类 env。
 * class_value_dyn 已就地改写 classMeta[clsId].parent（动态父）；本函数沿 parent 链
 * 查 static_get(父Id, keyId)，返回首个非 0 值（env 句柄，+1 编码）。0=无父 env。*/
__attribute__((export_name("class_env_parent_get")))
int64_t qz_guest_class_env_parent_get(int32_t clsId, int32_t keyId)
{
    int32_t seen[16]; int n = 0;
    int32_t cur = clsId;
    while (cur >= 0 && n < 16) {
        uint32_t off = qz_clsmeta_item_off(cur);
        if (!off) break;
        int32_t parent;
        memcpy(&parent, (const void *)(uintptr_t)(off + 4), 4);
        if (parent < 0) break;
        for (int i = 0; i < n; i++) if (seen[i] == parent) return 0;
        seen[n++] = parent;
        int64_t v = qz_guest_static_get(parent, keyId);
        if (v != 0) return v;
        cur = parent;
    }
    return 0;
}

static int qz_tagged_truthy(int64_t v);
static int qz_instanceof_cls_has_instance(int32_t clsId, int64_t x, int *out)
{
    int32_t hiId = qz_str_id_of("@@hasInstance", 13);
    if (hiId < 0) return 0;
    int32_t hn = 0;
    int32_t slot = qz_clsmeta_static_chain(clsId, hiId, &hn);
    if (!slot) return 0;
    int64_t self = (int64_t)(((uint64_t)0x7FFE << 48) | (uint32_t)clsId);
    int64_t r = ((qz_cls_fn)(uintptr_t)(uint32_t)slot)(self, x, QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE);
    *out = qz_tagged_truthy(r) ? 1 : 0;
    return 1;
}
static int qz_instanceof_proto_chain_has(JSContext *ctx, JSValue o, int32_t clsId)
{
    if (!JS_IsObject(o)) return 0;
    JSValue tp = qz_class_proto_obj(ctx, clsId);
    int hit = 0;
    JSValue cur = JS_GetPrototype(ctx, o);
    for (int guard = 0; guard < 256 && JS_IsObject(cur); guard++) {
        if (JS_VALUE_GET_PTR(cur) == JS_VALUE_GET_PTR(tp)) { hit = 1; break; }
        JSValue nxt = JS_GetPrototype(ctx, cur);
        JS_FreeValue(ctx, cur);
        cur = nxt;
    }
    if (JS_IsObject(cur)) JS_FreeValue(ctx, cur);
    JS_FreeValue(ctx, tp);
    return hit;
}

/* instanceof_dyn(x, rhs) → i64：动态右值 instanceof。rhs 是类值(0x7FFE|clsId)。*/
__attribute__((export_name("instanceof_dyn")))
int64_t qz_guest_instanceof_dyn(int64_t x, int64_t rhs)
{
    uint64_t r = (uint64_t)rhs;
    uint16_t rtag = (uint16_t)(r >> 48);
    /* 右值是普通函数（闭包值 / 宿主函数）时按 JS 原生 instanceof：查原型链。
     * `inst instanceof ctor`（ctor = function 表达式）走这条——类值路径只认
     * 0x7FFE，会误判 false。*/
    uint32_t rlow = (uint32_t)(r & 0xFFFFFFFFu);
    if (rtag == 0x7FFF || rtag == 0x7FFD || (rtag == 0x7FF9 && rlow >= 3 && rlow < QZ_POJO_MIN_OFF)) {
        if (!g_current_rt) return (int64_t)((uint64_t)0x7FFC << 48);
        JSContext *ctx = qz_get_active_jsctx(g_current_rt);
        if (!ctx) return (int64_t)((uint64_t)0x7FFC << 48);
        JSValue f = qz_tojs(ctx, rhs);
        if (!JS_IsFunction(ctx, f)) {
            const char *msg = JS_IsObject(f) ? "Right-hand side of 'instanceof' is not callable"
                                             : "Right-hand side of 'instanceof' is not an object";
            JS_FreeValue(ctx, f);
            JS_ThrowTypeError(ctx, "%s", msg);
            JSValue ex = JS_GetException(ctx);
            if (!JS_IsException(ex)) qz_set_throw(ctx, ex); else JS_FreeValue(ctx, ex);
            return (int64_t)((uint64_t)0x7FF9 << 48);
        }
        /* Arrow closures carry a flag in the closure cell ([off+16]); like a real arrow they have no
         * `prototype`, so `x instanceof arrow` must throw (mirrors the non-object-prototype path). */
        if (rtag == 0x7FFF) {
            int32_t arrow = 0;
            memcpy(&arrow, (const unsigned char *)(uintptr_t)((uint32_t)r + 16), 4);
            if (arrow & 1) {
                JS_ThrowTypeError(ctx, "Function has non-object prototype 'undefined' in instanceof check");
                JSValue ex = JS_GetException(ctx);
                if (!JS_IsException(ex)) qz_set_throw(ctx, ex); else JS_FreeValue(ctx, ex);
                JS_FreeValue(ctx, f);
                return (int64_t)((uint64_t)0x7FF9 << 48);
            }
        }
        JSValue obj = qz_tojs(ctx, x);
        JSValue proto = JS_GetPropertyStr(ctx, obj, "constructor");
        (void)proto;
        JSValue fproto = JS_GetPropertyStr(ctx, f, "prototype");
        if (!JS_IsObject(fproto)) {
            /* JS [[HasInstance]]: a non-object `prototype` throws TypeError with the value's ToString
             * (arrow functions have none). Without this the check fell through to a silent false. */
            JSValue sval = JS_ToString(ctx, fproto);
            const char *cs = JS_ToCString(ctx, sval);
            JS_ThrowTypeError(ctx, "Function has non-object prototype '%s' in instanceof check", cs ? cs : "undefined");
            if (cs) JS_FreeCString(ctx, cs);
            JS_FreeValue(ctx, sval);
            JSValue ex = JS_GetException(ctx);
            if (!JS_IsException(ex)) qz_set_throw(ctx, ex); else JS_FreeValue(ctx, ex);
            JS_FreeValue(ctx, fproto); JS_FreeValue(ctx, proto);
            JS_FreeValue(ctx, obj); JS_FreeValue(ctx, f);
            return (int64_t)((uint64_t)0x7FF9 << 48);
        }
        /* 沿 obj 的原型链找 f.prototype */
        int hit = 0;
        JSValue cur = JS_GetPrototype(ctx, obj);
        for (int guard = 0; guard < 256 && JS_IsObject(cur); guard++) {
            int same = JS_VALUE_GET_PTR(cur) == JS_VALUE_GET_PTR(fproto);
            if (same) { hit = 1; break; }
            JSValue nxt = JS_GetPrototype(ctx, cur);
            JS_FreeValue(ctx, cur);
            cur = nxt;
        }
        if (JS_IsObject(cur)) JS_FreeValue(ctx, cur);
        JS_FreeValue(ctx, proto); JS_FreeValue(ctx, fproto);
        JS_FreeValue(ctx, obj); JS_FreeValue(ctx, f);
        return (int64_t)(((uint64_t)0x7FFC << 48) | (hit ? 1u : 0u));
    }
    if (rtag != 0x7FFE) {
        /* 非类值、非函数右值：V8 抛 TypeError（对象 → not callable；原始值 → not an object）。 */
        JSContext *ctx2 = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
        if (ctx2) {
            JSValue rv = qz_tojs(ctx2, rhs);
            const char *msg = JS_IsObject(rv) ? "Right-hand side of 'instanceof' is not callable"
                                              : "Right-hand side of 'instanceof' is not an object";
            JS_FreeValue(ctx2, rv);
            JS_ThrowTypeError(ctx2, "%s", msg);
            JSValue ex = JS_GetException(ctx2);
            if (!JS_IsException(ex)) qz_set_throw(ctx2, ex); else JS_FreeValue(ctx2, ex);
        }
        return (int64_t)((uint64_t)0x7FF9 << 48);
    }
    if (qz_clsvalue_of(rhs) < 0) {
        JSContext *ctx3 = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
        if (ctx3) {
            JS_ThrowTypeError(ctx3, "Right-hand side of 'instanceof' is not callable");
            JSValue ex = JS_GetException(ctx3);
            if (!JS_IsException(ex)) qz_set_throw(ctx3, ex); else JS_FreeValue(ctx3, ex);
        }
        return (int64_t)((uint64_t)0x7FF9 << 48);
    }
    int32_t targetCls = (int32_t)(r & 0xFFFFFFFFu);
    { int hb = 0; if (qz_instanceof_cls_has_instance(targetCls, x, &hb))
        return (int64_t)(((uint64_t)0x7FFC << 48) | (hb ? 1u : 0u)); }
    uint64_t xu = (uint64_t)x;
    if ((uint16_t)(xu >> 48) == 0x7FFD) {   // 宿主承载实例（extends 内建）：__qzClsId → classMeta 父链比对
        JSContext *ctx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
        if (!ctx) return (int64_t)((uint64_t)0x7FFC << 48);
        JSValue o = qz_tojs(ctx, x);
        JSValue cidv = JS_GetPropertyStr(ctx, o, "__qzClsId");
        int32_t cid = -1;
        if (JS_IsNumber(cidv)) { int32_t ci = -1; JS_ToInt32(ctx, &ci, cidv); cid = ci; }
        JS_FreeValue(ctx, cidv);
        int32_t cur = cid, guard = 0;
        while (cur >= 0 && guard++ < 64) {
            if (cur == targetCls) { JS_FreeValue(ctx, o); return (int64_t)((uint64_t)0x7FFC << 48 | 1); }
            uint32_t moff = qz_clsmeta_item_off(cur);
            if (!moff) break;
            int32_t p; memcpy(&p, (const unsigned char *)(uintptr_t)moff + 4, 4); cur = p;
        }
        int hit = qz_instanceof_proto_chain_has(ctx, o, targetCls);
        JS_FreeValue(ctx, o);
        return (int64_t)(((uint64_t)0x7FFC << 48) | (hit ? 1u : 0u));
    }
    if ((uint16_t)(xu >> 48) != 0x7FFE) {
        if ((uint16_t)(xu >> 48) == 0x7FFB) return (int64_t)((uint64_t)0x7FFC << 48);
        JSContext *ctx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
        if (!ctx) return (int64_t)((uint64_t)0x7FFC << 48);
        JSValue o = qz_tojs(ctx, x);
        int hit = qz_instanceof_proto_chain_has(ctx, o, targetCls);
        JS_FreeValue(ctx, o);
        return (int64_t)(((uint64_t)0x7FFC << 48) | (hit ? 1u : 0u));
    }
    uint32_t off = (uint32_t)(xu & 0xFFFFFFFFu);
    int32_t selfCls; memcpy(&selfCls, (const unsigned char *)(uintptr_t)off, 4);
    /* 沿父链比对 */
    int32_t cur = selfCls, guard = 0;
    while (cur >= 0 && guard++ < 64) {
        if (cur == targetCls) return (int64_t)((uint64_t)0x7FFC << 48 | 1);
        uint32_t moff = qz_clsmeta_item_off(cur);
        if (!moff) break;
        int32_t p; memcpy(&p, (const unsigned char *)(uintptr_t)moff + 4, 4);
        cur = p;
    }
    return (int64_t)((uint64_t)0x7FFC << 48);
}

/* brand_check(x, clsId) → i64：实例 brand 校验（x 是 clsId 或其后代实例）。*/
__attribute__((export_name("brand_check")))
int64_t qz_guest_brand_check(int64_t x, int32_t clsId)
{
    uint64_t u = (uint64_t)x;
    uint16_t hi = (uint16_t)(u >> 48);
    uint32_t low = (uint32_t)(u & 0xFFFFFFFFu);
    int isObj = (hi == 0x7FF9 && low >= 8) || hi == 0x7FFE || hi == 0x7FFD || hi == 0x7FFB || hi == 0x7FFF;
    if (!isObj) {
        if (g_current_rt) {
            JSContext *ctx = qz_get_active_jsctx(g_current_rt);
            if (ctx) qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot use 'in' operator on non-object"));
        }
        return 0;
    }
    int64_t r = qz_guest_instanceof_dyn(x, (int64_t)((uint64_t)0x7FFE << 48 | (uint32_t)clsId));
    return r;
}

/* ── 静态字段存储：(clsId, nameStrId) → tagged 值 ────────────────────────
 * classMeta 只描述方法表；静态**字段**的值是运行期状态，存这里。开放寻址，
 * 键空间小（每个类的静态字段数 × 类数），容量 256 够用；满则静默丢弃（不崩）。*/
#define QZ_CKS_LENGTH (-1000001)
#define QZ_CKS_NAME (-1000002)
#define QZ_CKS_PROTOTYPE (-1000003)

static void qz_class_state_reset(void)
{
    for (int32_t i = 0; i < g_dyncls_n; i++) free((void *)(uintptr_t)g_dyncls[i].off);
    g_dyncls_n = 0; g_dyncls_next = -1;
    g_clsprops_n = 0;
    g_clsstates_n = 0;
    qz_dynstr_reset();
}

static int qz_clsmeta_static_field_own(int32_t clsId, int32_t nameStrId)
{
    uint32_t off = qz_clsmeta_item_off(clsId);
    if (!off) return 0;
    const unsigned char *p = (const unsigned char *)(uintptr_t)off;
    int32_t nMethods, nStatics, nAccessors, nStaticAcc, nStaticFields;
    memcpy(&nMethods, p + 16, 4); memcpy(&nStatics, p + 20, 4);
    memcpy(&nAccessors, p + 24, 4); memcpy(&nStaticAcc, p + 28, 4);
    memcpy(&nStaticFields, p + 32, 4);
    const unsigned char *q = p + QZ_CLSMETA_HDR + nMethods * 16 + nStatics * 12
                              + nAccessors * 12 + nStaticAcc * 12;
    for (int32_t i = 0; i < nStaticFields; i++) {
        int32_t nid; memcpy(&nid, q + i * 4, 4);
        if (nid == nameStrId) return 1;
    }
    return 0;
}
static int qz_sid_lit(int32_t sid, const char *lit)
{
    size_t len = strlen(lit);
    if (sid == QZ_CKS_LENGTH) return !strcmp(lit, "length");
    if (sid == QZ_CKS_NAME) return !strcmp(lit, "name");
    if (sid == QZ_CKS_PROTOTYPE) return !strcmp(lit, "prototype");
    if (sid < 0) return 0;
    size_t l = 0;
    const char *s = qz_str_by_id(sid, &l);
    return s && l == len && !memcmp(s, lit, len);
}
static int qz_sid_inherent(int32_t sid)
{
    if (qz_sid_lit(sid, "length")) return 1;
    if (qz_sid_lit(sid, "name")) return 2;
    if (qz_sid_lit(sid, "prototype")) return 3;
    return 0;
}
static int qz_class_name_internal(int32_t sid)
{
    if (sid < 0) return 0;
    size_t l = 0;
    const char *s = qz_str_by_id(sid, &l);
    if (!s) return 1;
    if (l && s[0] == '#') return 1;
    if (l == 8 && !memcmp(s, "__qz_sei", 8)) return 1;
    if (l >= 4 && !memcmp(s, "@@qz", 4)) return 1;
    return 0;
}
static int32_t qz_cks_sid(int inh)
{
    if (inh == 1) { int32_t s = qz_str_id_of("length", 6); return s >= 0 ? s : QZ_CKS_LENGTH; }
    if (inh == 2) { int32_t s = qz_str_id_of("name", 4); return s >= 0 ? s : QZ_CKS_NAME; }
    if (inh == 3) { int32_t s = qz_str_id_of("prototype", 9); return s >= 0 ? s : QZ_CKS_PROTOTYPE; }
    return -1;
}
static int32_t qz_clsprop_norm_sid(int32_t sid)
{
    int inh = qz_sid_inherent(sid);
    return inh ? qz_cks_sid(inh) : sid;
}
static qz_clsprop_t *qz_clsprop_seed_meta(int32_t clsId, int32_t sid)
{
    int32_t k = qz_clsprop_find(clsId, sid);
    if (k >= 0) return &g_clsprops[k];
    if (qz_clsmeta_static_field_own(clsId, sid)) {
        qz_clsprop_t *p = qz_clsprop_add(clsId, sid);
        if (!p) return NULL;
        p->kind = 1; p->w = 1; p->e = 1; p->c = 1; p->raw = QZ_UNDEF_HANDLE;
        return p;
    }
    int32_t gs = qz_clsmeta_static_accessor_slot(clsId, sid, 0);
    int32_t ss = qz_clsmeta_static_accessor_slot(clsId, sid, 1);
    if (gs != -2 || ss != -2) {
        qz_clsprop_t *p = qz_clsprop_add(clsId, sid);
        if (!p) return NULL;
        p->kind = 2; p->w = 0; p->e = 0; p->c = 1;
        p->gm = gs > 0 ? 1 : 0; p->sm = ss > 0 ? 1 : 0;
        return p;
    }
    int32_t slot = qz_clsmeta_static_slot(clsId, sid, NULL);
    if (slot > 0) {
        qz_clsprop_t *p = qz_clsprop_add(clsId, sid);
        if (!p) return NULL;
        p->kind = 1; p->w = 1; p->e = 0; p->c = 1; p->mslot = slot;
        return p;
    }
    return NULL;
}
static void qz_clsstate_load(int32_t clsId)
{
    qz_clsstate_t *s = qz_clsstate_of(clsId);
    if (!s || s->loaded) return;
    s->loaded = 1;
    for (int inh = 1; inh <= 3; inh++) {
        int32_t sid = qz_cks_sid(inh);
        qz_clsprop_t *p = qz_clsprop_add(clsId, sid);
        if (!p) continue;
        p->kind = 1; p->w = 0; p->e = 0; p->c = inh == 3 ? 0 : 1;
        p->intrinsic = (uint8_t)inh; p->raw = QZ_UNDEF_HANDLE;
    }
    uint32_t off = qz_clsmeta_item_off(clsId);
    if (!off) return;
    const unsigned char *p = (const unsigned char *)(uintptr_t)off;
    int32_t nMethods, nStatics, nAccessors, nStaticAcc, nStaticFields, nStaticOrder;
    memcpy(&nMethods, p + 16, 4); memcpy(&nStatics, p + 20, 4);
    memcpy(&nAccessors, p + 24, 4); memcpy(&nStaticAcc, p + 28, 4);
    memcpy(&nStaticFields, p + 32, 4); memcpy(&nStaticOrder, p + 48, 4);
    const unsigned char *q = p + QZ_CLSMETA_HDR;
    const unsigned char *qStatics = q + nMethods * 16;
    const unsigned char *qAcc = qStatics + nStatics * 12 + nAccessors * 12;
    const unsigned char *qFields = qAcc + nStaticAcc * 12;
    const unsigned char *qOrder = qFields + nStaticFields * 4;
    for (int32_t i = 0; i < nStaticOrder; i++) {
        int32_t sid; memcpy(&sid, qOrder + i * 4, 4);
        qz_clsprop_seed_meta(clsId, sid);
    }
    for (int32_t i = 0; i < nStaticFields; i++) {
        int32_t sid; memcpy(&sid, qFields + i * 4, 4);
        qz_clsprop_seed_meta(clsId, sid);
    }
    for (int32_t i = 0; i < nStaticAcc; i++) {
        int32_t sid; memcpy(&sid, qAcc + i * 12, 4);
        qz_clsprop_seed_meta(clsId, sid);
    }
    for (int32_t i = 0; i < nStatics; i++) {
        int32_t sid; memcpy(&sid, qStatics + i * 12, 4);
        qz_clsprop_seed_meta(clsId, sid);
    }
}
static qz_clsprop_t *qz_clsprop_lookup(int32_t clsId, int32_t sid, int seed_meta)
{
    if (sid == -1) return NULL;
    int32_t ns = qz_clsprop_norm_sid(sid);
    qz_clsstate_load(clsId);
    int32_t k = qz_clsprop_find(clsId, ns);
    if (k >= 0) return &g_clsprops[k];
    return seed_meta ? qz_clsprop_seed_meta(clsId, ns) : NULL;
}
static qz_clsprop_t *qz_clsprop_own_live(int32_t clsId, int32_t sid)
{
    int32_t ns = qz_clsprop_norm_sid(sid);
    qz_clsstate_load(clsId);
    int32_t k = qz_clsprop_find(clsId, ns);
    if (k < 0) return NULL;
    return g_clsprops[k].kind ? &g_clsprops[k] : NULL;
}
static int qz_class_is_sealed_derived(int32_t clsId)
{
    qz_clsstate_load(clsId);
    qz_clsstate_t *s = qz_clsstate_of(clsId);
    if (!s || !(s->frozen || s->sealed || s->nonext)) return 0;
    for (int32_t i = 0; i < g_clsprops_n; i++) {
        const qz_clsprop_t *p = &g_clsprops[i];
        if (p->clsId == clsId && p->kind != 0 && p->c) return 0;
    }
    return 1;
}
static int qz_class_is_frozen_derived(int32_t clsId)
{
    qz_clsstate_load(clsId);
    qz_clsstate_t *s = qz_clsstate_of(clsId);
    if (!s || !(s->frozen || s->sealed || s->nonext)) return 0;
    for (int32_t i = 0; i < g_clsprops_n; i++) {
        const qz_clsprop_t *p = &g_clsprops[i];
        if (p->clsId != clsId || p->kind == 0) continue;
        if (p->c || (p->kind == 1 && p->w)) return 0;
    }
    return 1;
}
static int qz_class_name_is_internal_sid(int32_t sid) { return qz_class_name_internal(sid); }

static int64_t qz_static_chain_get(int32_t clsId, int32_t nameStrId, int32_t *hit)
{
    if (hit) *hit = 0;
    int32_t cur = clsId, guard = 0;
    while (cur >= 0 && guard++ < 64) {
        qz_clsprop_t *p = qz_clsprop_own_live(cur, nameStrId);
        if (p && p->kind == 1 && p->mslot == 0) {
            if (hit) *hit = 1;
            return p->raw;
        }
        uint32_t off = qz_clsmeta_item_off(cur);
        if (!off) break;
        int32_t parent; memcpy(&parent, (const unsigned char *)(uintptr_t)off + 4, 4);
        if (parent == cur) break;
        cur = parent;
    }
    return 0;
}

static struct { int32_t cid; JSValue obj; } g_cls_proto_cache[64];
static int g_cls_proto_n = 0;
static struct { int32_t cid, slot, kind, n, rest; JSValue fn; } g_cls_inst_fn_cache[256];
static int g_cls_inst_fn_n = 0;

static void qz_class_proto_reset(void)
{
    JSContext *ctx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
    if (ctx) {
        for (int i = 0; i < g_cls_proto_n; i++)
            JS_FreeValue(ctx, g_cls_proto_cache[i].obj);
        for (int i = 0; i < g_cls_inst_fn_n; i++)
            JS_FreeValue(ctx, g_cls_inst_fn_cache[i].fn);
    }
    g_cls_proto_n = 0;
    g_cls_inst_fn_n = 0;
}
static void qz_cls_inst_fn_reset(void)
{
    JSContext *ctx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
    if (ctx) {
        for (int i = 0; i < g_cls_inst_fn_n; i++)
            JS_FreeValue(ctx, g_cls_inst_fn_cache[i].fn);
    }
    g_cls_inst_fn_n = 0;
}
static int32_t qz_class_proto_cls_of_js(JSContext *ctx, JSValueConst v)
{
    for (int i = 0; i < g_cls_proto_n; i++)
        if (JS_IsStrictEqual(ctx, g_cls_proto_cache[i].obj, v))
            return g_cls_proto_cache[i].cid;
    return -1;
}
static int64_t qz_inst_this_handle(JSContext *ctx, JSValueConst this_val)
{
    if (JS_IsUndefined(this_val)) return QZ_UNDEF_HANDLE;
    if (JS_IsNull(this_val)) return ((int64_t)0x7FF9 << 48) | 1;
    if (JS_IsObject(this_val)) {
        for (int i = 0; i < g_pojo_cache_n; i++)
            if (g_pojo_cache[i].is_inst &&
                JS_IsStrictEqual(ctx, g_pojo_cache[i].js, this_val))
                return ((int64_t)0x7FFE << 48) | (uint32_t)g_pojo_cache[i].off;
        return qz_host_obj_handle(ctx, JS_DupValue(ctx, this_val));
    }
    return qz_ret(ctx, JS_DupValue(ctx, this_val));
}
static JSValue qz_js_inst_fn_cb(JSContext *ctx, JSValueConst this_val, int argc,
                                JSValueConst *argv, int magic, JSValueConst *func_data)
{
    int32_t slot = 0, n = 0, rest = 0;
    JS_ToInt32(ctx, &slot, func_data[0]);
    JS_ToInt32(ctx, &n, func_data[1]);
    JS_ToInt32(ctx, &rest, func_data[2]);
    int64_t self = qz_inst_this_handle(ctx, this_val);
    int64_t a[4] = { QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE };
    if (magic == 1) {
        /* getter：无实参 */
    } else if (magic == 2) {
        if (argc > 0) a[0] = qz_ret(ctx, argv[0]);
    } else if (rest) {
        int32_t nFix = n - 1;
        if (nFix < 0) nFix = 0;
        if (nFix > 3) nFix = 3;
        for (int32_t i = 0; i < nFix && i < argc; i++) a[i] = qz_ret(ctx, argv[i]);
        JSValue ra = JS_NewArray(ctx);
        for (int32_t i = nFix; i < argc; i++)
            JS_SetPropertyUint32(ctx, ra, (uint32_t)(i - nFix), JS_DupValue(ctx, argv[i]));
        a[nFix] = qz_new_arr_from_js(ctx, ra);
        JS_FreeValue(ctx, ra);
    } else {
        for (int32_t i = 0; i < argc && i < 4; i++) a[i] = qz_ret(ctx, argv[i]);
    }
    if (n > 4 && magic == 0 && !rest) {
        JSValue ra = JS_NewArray(ctx);
        for (int32_t i = 3; i < argc; i++)
            JS_SetPropertyUint32(ctx, ra, (uint32_t)(i - 3), JS_DupValue(ctx, argv[i]));
        g_method_ovf = qz_new_arr_from_js(ctx, ra);
        JS_FreeValue(ctx, ra);
    }
    int64_t prevArgs = g_method_args;
    g_method_args = qz_args_array_from_js(ctx, argc, argv);
    int64_t r = slot > 0
        ? ((qz_cls_fn)(uintptr_t)(uint32_t)slot)(self, a[0], a[1], a[2], a[3])
        : QZ_UNDEF_HANDLE;
    g_method_args = prevArgs;
    if (n > 4 && magic == 0 && !rest) g_method_ovf = 0;
    if (qz_js_throw_pending_wasm(ctx)) return JS_EXCEPTION;
    return qz_tojs(ctx, r);
}
static JSValue qz_cls_inst_method_fn(JSContext *ctx, int32_t clsId, int32_t slot,
                                     int32_t n, int32_t rest, int kind)
{
    for (int i = 0; i < g_cls_inst_fn_n; i++)
        if (g_cls_inst_fn_cache[i].cid == clsId && g_cls_inst_fn_cache[i].slot == slot &&
            g_cls_inst_fn_cache[i].kind == kind && g_cls_inst_fn_cache[i].n == n &&
            g_cls_inst_fn_cache[i].rest == rest)
            return JS_DupValue(ctx, g_cls_inst_fn_cache[i].fn);
    JSValue data[3] = { JS_NewInt32(ctx, slot), JS_NewInt32(ctx, n), JS_NewInt32(ctx, rest) };
    JSValue fn = JS_NewCFunctionData(ctx, qz_js_inst_fn_cb, 0, kind, 3, data);
    if (g_cls_inst_fn_n < 256) {
        g_cls_inst_fn_cache[g_cls_inst_fn_n].cid = clsId;
        g_cls_inst_fn_cache[g_cls_inst_fn_n].slot = slot;
        g_cls_inst_fn_cache[g_cls_inst_fn_n].kind = kind;
        g_cls_inst_fn_cache[g_cls_inst_fn_n].n = n;
        g_cls_inst_fn_cache[g_cls_inst_fn_n].rest = rest;
        g_cls_inst_fn_cache[g_cls_inst_fn_n].fn = JS_DupValue(ctx, fn);
        g_cls_inst_fn_n++;
    }
    return fn;
}
static JSValue qz_meta_key_js(JSContext *ctx, int32_t sid)
{
    qz_ckey_t k;
    k.sid = sid; k.is_sym = 0;
    size_t l = 0;
    const char *s = qz_str_by_id(sid, &l);
    if (s && l >= 2 && s[0] == '@' && s[1] == '@') k.is_sym = 1;
    return qz_class_key_to_js(ctx, k);
}
static JSValue qz_js_proto_ctor_cb(JSContext *ctx, JSValueConst this_val, int argc,
                                   JSValueConst *argv)
{
    (void)ctx; (void)this_val; (void)argc; (void)argv;
    return JS_UNDEFINED;
}
static JSValue qz_class_proto_obj(JSContext *ctx, int32_t clsId)
{
    for (int i = 0; i < g_cls_proto_n; i++)
        if (g_cls_proto_cache[i].cid == clsId)
            return JS_DupValue(ctx, g_cls_proto_cache[i].obj);
    uint32_t off = qz_clsmeta_item_off(clsId);
    const unsigned char *p = (const unsigned char *)(uintptr_t)off;
    int32_t parent = -1, builtinPid = -1;
    if (off) {
        memcpy(&parent, p + 4, 4);
        memcpy(&builtinPid, p + 36, 4);
    }
    JSValue o = JS_NewObject(ctx);
    if (parent >= 0 && parent != clsId) {
        JSValue pp = qz_class_proto_obj(ctx, parent);
        JS_SetPrototype(ctx, o, pp);
        JS_FreeValue(ctx, pp);
    } else if (off && builtinPid >= 0) {
        size_t bl = 0;
        const char *bn = qz_str_by_id(builtinPid, &bl);
        if (bn && bl > 0 && bl < 120) {
            char bname[128];
            memcpy(bname, bn, bl); bname[bl] = '\0';
            JSValue ctor = qz_global_path(ctx, bname);
            if (JS_IsObject(ctor) || JS_IsFunction(ctx, ctor)) {
                JSValue bp = JS_GetPropertyStr(ctx, ctor, "prototype");
                if (JS_IsObject(bp)) JS_SetPrototype(ctx, o, bp);
                JS_FreeValue(ctx, bp);
            }
            JS_FreeValue(ctx, ctor);
        }
    }
    if (off) {
        int32_t ctorLen = 0;
        memcpy(&ctorLen, p + 44, 4);
        int32_t nameSid = -1;
        memcpy(&nameSid, p + 40, 4);
        JSValue ctor = JS_NewCFunction(ctx, qz_js_proto_ctor_cb, "constructor",
                                       ctorLen > 0 ? ctorLen : 0);
        size_t nl = 0;
        const char *ns = nameSid >= 0 ? qz_str_by_id(nameSid, &nl) : NULL;
        if (ns && nl > 0)
            JS_DefinePropertyValueStr(ctx, ctor, "name", JS_NewStringLen(ctx, ns, nl),
                                      JS_PROP_CONFIGURABLE);
        JS_DefinePropertyValueStr(ctx, o, "constructor", ctor,
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        int32_t nMethods = 0, nStatics = 0, nAccessors = 0;
        memcpy(&nMethods, p + 16, 4); memcpy(&nStatics, p + 20, 4);
        memcpy(&nAccessors, p + 24, 4);
        const unsigned char *q = p + QZ_CLSMETA_HDR;
        for (int32_t i = 0; i < nMethods; i++) {
            int32_t nid = 0, slot = 0, n = 0; int8_t rest = 0;
            memcpy(&nid, q, 4); memcpy(&slot, q + 4, 4); memcpy(&n, q + 8, 4);
            memcpy(&rest, q + 12, 1);
            JSValue key = qz_meta_key_js(ctx, nid);
            JSAtom a = JS_ValueToAtom(ctx, key);
            JS_FreeValue(ctx, key);
            if (a != JS_ATOM_NULL) {
                JSValue fn = qz_cls_inst_method_fn(ctx, clsId, slot, n, rest ? 1 : 0, 0);
                JS_DefinePropertyValue(ctx, o, a, fn,
                                       JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
                JS_FreeAtom(ctx, a);
            }
            q += 16;
        }
        q = p + QZ_CLSMETA_HDR + nMethods * 16 + nStatics * 12;
        for (int32_t i = 0; i < nAccessors; i++) {
            int32_t nid = 0, gs = -1, ss = -1;
            memcpy(&nid, q, 4); memcpy(&gs, q + 4, 4); memcpy(&ss, q + 8, 4);
            JSValue key = qz_meta_key_js(ctx, nid);
            JSAtom a = JS_ValueToAtom(ctx, key);
            JS_FreeValue(ctx, key);
            if (a != JS_ATOM_NULL) {
                JSValue gv = gs > 0 ? qz_cls_inst_method_fn(ctx, clsId, gs, 0, 0, 1) : JS_UNDEFINED;
                JSValue sv = ss > 0 ? qz_cls_inst_method_fn(ctx, clsId, ss, 0, 0, 2) : JS_UNDEFINED;
                JS_DefinePropertyGetSet(ctx, o, a, gv, sv, JS_PROP_CONFIGURABLE);
                JS_FreeAtom(ctx, a);
            }
            q += 12;
        }
    }
    if (g_cls_proto_n < 64) {
        g_cls_proto_cache[g_cls_proto_n].cid = clsId;
        g_cls_proto_cache[g_cls_proto_n].obj = JS_DupValue(ctx, o);
        g_cls_proto_n++;
    }
    return o;
}
static int32_t qz_clsmeta_name_sid(int32_t clsId)
{
    uint32_t off = qz_clsmeta_item_off(clsId);
    if (!off) return -1;
    int32_t sid = -1; memcpy(&sid, (const unsigned char *)(uintptr_t)(off + 40), 4);
    return sid;
}
static int32_t qz_clsmeta_ctor_len(int32_t clsId)
{
    uint32_t off = qz_clsmeta_item_off(clsId);
    if (!off) return 0;
    int32_t n = 0; memcpy(&n, (const unsigned char *)(uintptr_t)(off + 44), 4);
    return n;
}
static JSValue qz_js_cls_fn_cb(JSContext *ctx, JSValueConst this_val, int argc,
                               JSValueConst *argv, int magic, JSValueConst *func_data)
{
    (void)this_val;
    int32_t clsId = 0, slot = 0;
    JS_ToInt32(ctx, &clsId, func_data[0]);
    JS_ToInt32(ctx, &slot, func_data[1]);
    int64_t self = ((int64_t)0x7FFE << 48) | (uint32_t)clsId;
    int64_t a0 = QZ_UNDEF_HANDLE, a1 = QZ_UNDEF_HANDLE, a2 = QZ_UNDEF_HANDLE, a3 = QZ_UNDEF_HANDLE;
    if (magic == 2) {
        if (argc > 0) a0 = qz_ret(ctx, argv[0]);
        int64_t prevArgs = g_method_args;
        g_method_args = qz_args_array_from_js(ctx, argc, argv);
        if (slot > 0) ((qz_cls_fn)(uintptr_t)(uint32_t)slot)(self, a0, a1, a2, a3);
        g_method_args = prevArgs;
        if (qz_js_throw_pending_wasm(ctx)) return JS_EXCEPTION;
        return JS_UNDEFINED;
    }
    if (magic == 0) {
        if (argc > 0) a0 = qz_ret(ctx, argv[0]);
        if (argc > 1) a1 = qz_ret(ctx, argv[1]);
        if (argc > 2) a2 = qz_ret(ctx, argv[2]);
        if (argc > 3) a3 = qz_ret(ctx, argv[3]);
    }
    int64_t prevArgs = g_method_args;
    g_method_args = qz_args_array_from_js(ctx, argc, argv);
    int64_t r = slot > 0 ? ((qz_cls_fn)(uintptr_t)(uint32_t)slot)(self, a0, a1, a2, a3) : QZ_UNDEF_HANDLE;
    g_method_args = prevArgs;
    if (qz_js_throw_pending_wasm(ctx)) return JS_EXCEPTION;
    return qz_tojs(ctx, r);
}
static JSValue qz_cls_method_fn(JSContext *ctx, int32_t clsId, int32_t slot, int kind)
{
    static struct { int32_t cid, slot, kind; JSValue fn; } cache[128];
    static int n = 0;
    for (int i = 0; i < n; i++)
        if (cache[i].cid == clsId && cache[i].slot == slot && cache[i].kind == kind)
            return JS_DupValue(ctx, cache[i].fn);
    JSValue data[2] = { JS_NewInt32(ctx, clsId), JS_NewInt32(ctx, slot) };
    JSValue fn = JS_NewCFunctionData(ctx, qz_js_cls_fn_cb, 0, kind, 2, data);
    if (n < 128) { cache[n].cid = clsId; cache[n].slot = slot; cache[n].kind = kind;
                   cache[n].fn = JS_DupValue(ctx, fn); n++; }
    return fn;
}
static int64_t qz_class_method_fn_handle(JSContext *ctx, int32_t ownerClsId, int32_t slot, int kind)
{
    JSValue fn = qz_cls_method_fn(ctx, ownerClsId, slot, kind);
    int64_t h = qz_ret(ctx, fn);
    JS_FreeValue(ctx, fn);
    return h;
}
static int64_t qz_cls_invoke_slot(JSContext *ctx, int32_t slot, int64_t self, int64_t a0)
{
    (void)ctx;
    if (slot <= 0) return QZ_UNDEF_HANDLE;
    return ((qz_cls_fn)(uintptr_t)(uint32_t)slot)(self, a0, QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE);
}
static int64_t qz_cls_invoke_setter(JSContext *ctx, int32_t slot, int64_t self, int64_t val)
{
    if (slot <= 0) return QZ_UNDEF_HANDLE;
    JSValue v = qz_tojs(ctx, val);
    int64_t prevArgs = g_method_args;
    g_method_args = qz_args_array_from_js(ctx, 1, &v);
    int64_t r = ((qz_cls_fn)(uintptr_t)(uint32_t)slot)(self, val, QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE);
    g_method_args = prevArgs;
    JS_FreeValue(ctx, v);
    return r;
}
static JSValue qz_clsprop_fn_js(JSContext *ctx, int64_t ref)
{
    if (!ref) return JS_UNDEFINED;
    JSValue fn;
    if (((uint64_t)ref >> 48) == 0x7FFF) fn = qz_closure_materialize(ctx, (uint32_t)ref);
    else fn = qz_tojs(ctx, ref);
    if (!JS_IsFunction(ctx, fn)) { JS_FreeValue(ctx, fn); return JS_UNDEFINED; }
    return fn;
}
static JSValue qz_clsprop_get_fn(JSContext *ctx, int32_t owner, const qz_clsprop_t *p, int is_set)
{
    if (is_set) {
        if (p->sm) {
            int32_t slot = qz_clsmeta_static_accessor_slot(owner, p->sid, 1);
            return slot > 0 ? qz_cls_method_fn(ctx, owner, slot, 2) : JS_UNDEFINED;
        }
        return qz_clsprop_fn_js(ctx, p->setRef);
    }
    if (p->gm) {
        int32_t slot = qz_clsmeta_static_accessor_slot(owner, p->sid, 0);
        return slot > 0 ? qz_cls_method_fn(ctx, owner, slot, 1) : JS_UNDEFINED;
    }
    return qz_clsprop_fn_js(ctx, p->getRef);
}
static JSValue qz_clsprop_value_js(JSContext *ctx, int32_t owner, const qz_clsprop_t *p)
{
    if (p->intrinsic == 1) return JS_NewInt32(ctx, qz_clsmeta_ctor_len(owner));
    if (p->intrinsic == 2) {
        int32_t ns = qz_clsmeta_name_sid(owner);
        size_t l = 0; const char *s = ns >= 0 ? qz_str_by_id(ns, &l) : NULL;
        if (!s) { s = "C"; l = 1; }
        return JS_NewStringLen(ctx, s, l);
    }
    if (p->intrinsic == 3) return qz_class_proto_obj(ctx, owner);
    if (p->mslot > 0) return qz_cls_method_fn(ctx, owner, p->mslot, 0);
    return qz_tojs(ctx, p->raw);
}
static int64_t qz_clsprop_value_raw(JSContext *ctx, int32_t owner, const qz_clsprop_t *p)
{
    if (p->intrinsic || p->mslot > 0) {
        JSValue v = qz_clsprop_value_js(ctx, owner, p);
        int64_t h = qz_ret(ctx, v);
        JS_FreeValue(ctx, v);
        return h;
    }
    return p->raw;
}
static int64_t qz_clsprop_invoke_ref(JSContext *ctx, int64_t ref, int64_t recv, int is_set, int64_t val)
{
    if (!ref) return QZ_UNDEF_HANDLE;
    if (((uint64_t)ref >> 48) == 0x7FFF)
        return qz_guest_closure_call(ref, is_set ? val : 0, 0, 0, 0, QZ_UNDEF_HANDLE, recv);
    JSValue fn = qz_tojs(ctx, ref);
    if (!JS_IsFunction(ctx, fn)) { JS_FreeValue(ctx, fn); return QZ_UNDEF_HANDLE; }
    JSValue arg = is_set ? qz_tojs(ctx, val) : JS_UNDEFINED;
    JSValue r = is_set ? JS_Call(ctx, fn, JS_UNDEFINED, 1, &arg) : JS_Call(ctx, fn, JS_UNDEFINED, 0, NULL);
    int64_t out = QZ_UNDEF_HANDLE;
    if (JS_IsException(r)) {
        JSValue ex = JS_GetException(ctx);
        if (!JS_IsException(ex)) qz_set_throw(ctx, ex); else JS_FreeValue(ctx, ex);
    } else out = qz_ret(ctx, r);
    JS_FreeValue(ctx, r);
    if (is_set) JS_FreeValue(ctx, arg);
    JS_FreeValue(ctx, fn);
    return out;
}
static int32_t qz_class_key_sid(JSContext *ctx, int32_t clsId, JSValue key)
{
    (void)clsId;
    if (JS_IsSymbol(key)) return qz_sym_meta_sid(ctx, key);
    if (!JS_IsString(key)) {
        key = JS_ToString(ctx, key);
        if (JS_IsException(key)) { JS_FreeValue(ctx, JS_GetException(ctx)); return -1; }
    } else JS_DupValue(ctx, key);
    size_t l = 0;
    const char *s = JS_ToCStringLen(ctx, &l, key);
    int32_t sid = -1;
    if (s) {
        sid = qz_str_id_of(s, l);
        if (sid < 0) {
            if (l == 6 && !memcmp(s, "length", 6)) sid = QZ_CKS_LENGTH;
            else if (l == 4 && !memcmp(s, "name", 4)) sid = QZ_CKS_NAME;
            else if (l == 9 && !memcmp(s, "prototype", 9)) sid = QZ_CKS_PROTOTYPE;
        }
        JS_FreeCString(ctx, s);
    }
    JS_FreeValue(ctx, key);
    return sid;
}
static int qz_class_own_kind_at(int32_t clsId, int32_t sid)
{
    if (sid == -1) return 0;
    qz_clsprop_t *p = qz_clsprop_lookup(clsId, sid, 1);
    if (!p || p->kind == 0) return 0;
    return p->kind == 2 ? 2 : 1;
}
static int64_t qz_class_get_prop(JSContext *ctx, int32_t clsId, int32_t nameId, int64_t recv, int *found)
{
    if (found) *found = 0;
    int32_t cur = clsId, guard = 0;
    while (cur >= 0 && guard++ < 64) {
        qz_clsprop_t *p = qz_clsprop_own_live(cur, nameId);
        if (p) {
            if (found) *found = 1;
            if (p->kind == 2) {
                if (p->gm) {
                    int32_t slot = qz_clsmeta_static_accessor_slot(cur, p->sid, 0);
                    return slot > 0 ? qz_cls_invoke_slot(ctx, slot, recv, QZ_UNDEF_HANDLE) : QZ_UNDEF_HANDLE;
                }
                return p->getRef ? qz_clsprop_invoke_ref(ctx, p->getRef, recv, 0, 0) : QZ_UNDEF_HANDLE;
            }
            return qz_clsprop_value_raw(ctx, cur, p);
        }
        uint32_t off = qz_clsmeta_item_off(cur);
        if (!off) break;
        int32_t parent; memcpy(&parent, (const unsigned char *)(uintptr_t)(off + 4), 4);
        if (parent == cur) break;
        cur = parent;
    }
    return QZ_UNDEF_HANDLE;
}
static int qz_class_set_static_impl(JSContext *ctx, int32_t clsId, int32_t nameId, int64_t val, int throw_on_fail)
{
    if (nameId == -1) return 0;
    int64_t recv = ((int64_t)0x7FFE << 48) | (uint32_t)clsId;
    int32_t cur = clsId, guard = 0;
    while (cur >= 0 && guard++ < 64) {
        qz_clsprop_t *p = qz_clsprop_own_live(cur, nameId);
        if (p) {
            if (p->kind == 2) {
                if (p->sm) {
                    int32_t ss = qz_clsmeta_static_accessor_slot(cur, p->sid, 1);
                    if (ss > 0) { qz_cls_invoke_setter(ctx, ss, recv, val); return 1; }
                } else if (p->setRef) {
                    qz_clsprop_invoke_ref(ctx, p->setRef, recv, 1, val);
                    return 1;
                }
                if (throw_on_fail && ctx) qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot set property which has only a getter"));
                return 0;
            }
            if (!p->w) {
                if (throw_on_fail && ctx) qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot assign to read only property"));
                return 0;
            }
            if (p->clsId == clsId) {
                p->intrinsic = 0; p->mslot = 0; p->raw = val;
                return 1;
            }
            qz_clsstate_t *st = qz_clsstate_of(clsId);
            if (st && (st->frozen || st->sealed || st->nonext)) {
                if (throw_on_fail && ctx) qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot add property, object is not extensible"));
                return 0;
            }
            qz_clsprop_t *np = qz_clsprop_add(clsId, qz_clsprop_norm_sid(nameId));
            if (!np) return 0;
            np->kind = 1; np->w = 1; np->e = 1; np->c = 1; np->raw = val;
            np->intrinsic = 0; np->mslot = 0;
            return 1;
        }
        uint32_t off = qz_clsmeta_item_off(cur);
        if (!off) break;
        int32_t parent; memcpy(&parent, (const unsigned char *)(uintptr_t)(off + 4), 4);
        if (parent == cur) break;
        cur = parent;
    }
    qz_clsstate_t *st = qz_clsstate_of(clsId);
    if (st && (st->frozen || st->sealed || st->nonext)) {
        if (throw_on_fail && ctx) qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot add property, object is not extensible"));
        return 0;
    }
    qz_clsprop_t *np = qz_clsprop_add(clsId, qz_clsprop_norm_sid(nameId));
    if (!np) return 0;
    np->kind = 1; np->w = 1; np->e = 1; np->c = 1; np->raw = val;
    np->intrinsic = 0; np->mslot = 0;
    return 1;
}
static int qz_class_delete_static_impl(JSContext *ctx, int32_t clsId, int32_t nameId, int throw_on_fail)
{
    if (nameId == -1) return 1;
    qz_clsprop_t *p = qz_clsprop_own_live(clsId, nameId);
    if (!p) return 1;
    if (!p->c) {
        if (throw_on_fail && ctx) qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot delete property of object"));
        return 0;
    }
    p->kind = 0;
    return 1;
}
static void qz_static_delete(JSContext *ctx, int32_t clsId, int32_t nameStrId)
{
    qz_class_delete_static_impl(ctx, clsId, nameStrId, 1);
}
static JSValue qz_class_desc_obj(JSContext *ctx, int32_t clsId, int32_t sid, int *found)
{
    *found = 0;
    qz_clsprop_t *p = qz_clsprop_own_live(clsId, sid);
    if (!p) return JS_UNDEFINED;
    *found = 1;
    JSValue d = JS_NewObject(ctx);
    if (p->kind == 1) {
        JS_SetPropertyStr(ctx, d, "value", qz_clsprop_value_js(ctx, clsId, p));
        JS_SetPropertyStr(ctx, d, "writable", JS_NewBool(ctx, p->w != 0));
        JS_SetPropertyStr(ctx, d, "enumerable", JS_NewBool(ctx, p->e != 0));
        JS_SetPropertyStr(ctx, d, "configurable", JS_NewBool(ctx, p->c != 0));
    } else {
        JS_SetPropertyStr(ctx, d, "get", qz_clsprop_get_fn(ctx, clsId, p, 0));
        JS_SetPropertyStr(ctx, d, "set", qz_clsprop_get_fn(ctx, clsId, p, 1));
        JS_SetPropertyStr(ctx, d, "enumerable", JS_NewBool(ctx, p->e != 0));
        JS_SetPropertyStr(ctx, d, "configurable", JS_NewBool(ctx, p->c != 0));
    }
    return d;
}
static int qz_ckey_has(qz_ckey_t *arr, int n, int32_t sid)
{
    for (int i = 0; i < n; i++) if (arr[i].sid == sid) return 1;
    return 0;
}
static void qz_ckey_add(qz_ckey_t *arr, int *n, int cap, int32_t sid)
{
    if (sid == -1 || *n >= cap || qz_ckey_has(arr, *n, sid)) return;
    if (qz_class_name_internal(sid)) return;
    int sym = 0;
    if (sid >= 0) {
        size_t l = 0; const char *s = qz_str_by_id(sid, &l);
        if (s && l >= 2 && s[0] == '@' && s[1] == '@') sym = 1;
    }
    arr[*n].sid = sid; arr[*n].is_sym = sym; (*n)++;
}
static int qz_ckey_int_val(const qz_ckey_t *k)
{
    if (k->is_sym) return -1;
    char buf[32]; size_t l = 0; const char *s = NULL;
    if (k->sid == QZ_CKS_LENGTH) { s = "length"; l = 6; }
    else if (k->sid == QZ_CKS_NAME) { s = "name"; l = 4; }
    else if (k->sid == QZ_CKS_PROTOTYPE) { s = "prototype"; l = 9; }
    else if (k->sid >= 0) s = qz_str_by_id(k->sid, &l);
    if (!s || l == 0 || l >= sizeof(buf)) return -1;
    memcpy(buf, s, l); buf[l] = '\0';
    if (buf[0] == '0' && l > 1) return -1;
    long long v = 0;
    for (size_t i = 0; i < l; i++) {
        if (buf[i] < '0' || buf[i] > '9') return -1;
        v = v * 10 + (buf[i] - '0');
        if (v > 4294967294LL) return -1;
    }
    return (int)v;
}
static void qz_ckey_sort_strings(qz_ckey_t *arr, int n)
{
    int idx[256], ni = 0;
    for (int i = 0; i < n && i < 256; i++)
        if (qz_ckey_int_val(&arr[i]) >= 0) idx[ni++] = i;
    for (int i = 1; i < ni; i++) {
        int v = idx[i]; int vi = qz_ckey_int_val(&arr[v]);
        int j = i - 1;
        while (j >= 0 && qz_ckey_int_val(&arr[idx[j]]) > vi) { idx[j + 1] = idx[j]; j--; }
        idx[j + 1] = v;
    }
    qz_ckey_t tmp[256]; int m = 0;
    for (int i = 0; i < ni && m < 256; i++) tmp[m++] = arr[idx[i]];
    for (int i = 0; i < n && i < 256 && m < 256; i++)
        if (qz_ckey_int_val(&arr[i]) < 0) tmp[m++] = arr[i];
    for (int i = 0; i < m && i < 256; i++) arr[i] = tmp[i];
}
static int qz_class_own_keys_list(int32_t clsId, qz_ckey_t *out, int cap)
{
    qz_clsstate_load(clsId);
    int n = 0;
    for (int32_t i = 0; i < g_clsprops_n; i++) {
        qz_clsprop_t *p = &g_clsprops[i];
        if (p->clsId != clsId || p->kind == 0) continue;
        qz_ckey_add(out, &n, cap, p->sid);
    }
    qz_ckey_t str[256], sym[128];
    int ns = 0, ny = 0;
    for (int i = 0; i < n; i++) {
        if (out[i].is_sym) { if (ny < 128) sym[ny++] = out[i]; }
        else if (ns < 256) str[ns++] = out[i];
    }
    qz_ckey_sort_strings(str, ns);
    for (int i = 0; i < ns && i < cap; i++) out[i] = str[i];
    for (int i = 0; i < ny && ns + i < cap; i++) out[ns + i] = sym[i];
    return ns + ny < cap ? ns + ny : cap;
}
static JSValue qz_class_key_to_js(JSContext *ctx, qz_ckey_t k)
{
    if (k.is_sym) {
        size_t l = 0;
        const char *s = k.sid >= 0 ? qz_str_by_id(k.sid, &l) : NULL;
        if (s && l >= 2 && s[0] == '@' && s[1] == '@') {
            char nmbuf[64];
            size_t nl = l - 2;
            if (nl < sizeof(nmbuf)) {
                memcpy(nmbuf, s + 2, nl); nmbuf[nl] = '\0';
                JSValue g = JS_GetGlobalObject(ctx);
                JSValue S = JS_GetPropertyStr(ctx, g, "Symbol");
                JSValue v = JS_GetPropertyStr(ctx, S, nmbuf);
                JS_FreeValue(ctx, S); JS_FreeValue(ctx, g);
                if (JS_IsSymbol(v) || JS_IsObject(v)) return v;
                JS_FreeValue(ctx, v);
            }
        }
    }
    if (k.sid == QZ_CKS_LENGTH) return JS_NewString(ctx, "length");
    if (k.sid == QZ_CKS_NAME) return JS_NewString(ctx, "name");
    if (k.sid == QZ_CKS_PROTOTYPE) return JS_NewString(ctx, "prototype");
    size_t l = 0; const char *s = k.sid >= 0 ? qz_str_by_id(k.sid, &l) : NULL;
    if (!s) return JS_NewString(ctx, "");
    return JS_NewStringLen(ctx, s, l);
}
static JSValue qz_class_own_keys_array(JSContext *ctx, int32_t clsId, int enumOnly, int wantStrings, int wantSyms)
{
    qz_ckey_t keys[384];
    int n = qz_class_own_keys_list(clsId, keys, 384);
    JSValue arr = JS_NewArray(ctx);
    uint32_t outLen = 0;
    for (int i = 0; i < n; i++) {
        if (keys[i].is_sym ? !wantSyms : !wantStrings) continue;
        if (enumOnly) {
            qz_clsprop_t *p = qz_clsprop_own_live(clsId, keys[i].sid);
            if (!p || !p->e) continue;
        }
        JS_SetPropertyUint32(ctx, arr, outLen++, qz_class_key_to_js(ctx, keys[i]));
    }
    return arr;
}
static int qz_class_own_is_enum(int32_t clsId, int32_t sid)
{
    qz_clsprop_t *p = qz_clsprop_own_live(clsId, sid);
    return !!(p && p->e);
}
static int qz_class_has_prop(JSContext *ctx, int32_t clsId, JSValue key)
{
    int32_t sid = qz_class_key_sid(ctx, clsId, key);
    if (sid == -1) return 0;
    int32_t cur = clsId, guard = 0;
    while (cur >= 0 && guard++ < 64) {
        if (qz_clsprop_own_live(cur, sid)) return 1;
        uint32_t off = qz_clsmeta_item_off(cur);
        if (!off) break;
        int32_t parent; memcpy(&parent, (const unsigned char *)(uintptr_t)(off + 4), 4);
        if (parent == cur) break;
        cur = parent;
    }
    if (!JS_IsSymbol(key)) {
        JSValue kstr = JS_IsString(key) ? JS_DupValue(ctx, key) : JS_ToString(ctx, key);
        size_t l = 0;
        const char *s = kstr ? JS_ToCStringLen(ctx, &l, kstr) : NULL;
        if (s) {
            static const char *const fp[] = { "caller", "arguments", "constructor", "apply", "call", "bind", "toString" };
            int hit = 0;
            for (size_t i = 0; i < sizeof(fp) / sizeof(fp[0]); i++)
                if (strlen(fp[i]) == l && !memcmp(fp[i], s, l)) { hit = 1; break; }
            JS_FreeCString(ctx, s);
            if (hit) { JS_FreeValue(ctx, kstr); return 1; }
        }
        JS_FreeValue(ctx, kstr);
    }
    return 0;
}
static JSValue qz_class_desc_for_key(JSContext *ctx, int32_t clsId, JSValue key, int *found)
{
    int32_t sid = qz_class_key_sid(ctx, clsId, key);
    *found = 0;
    if (sid == -1) return JS_UNDEFINED;
    return qz_class_desc_obj(ctx, clsId, sid, found);
}
static JSValue qz_class_own_values_array(JSContext *ctx, int32_t clsId, int entries)
{
    qz_ckey_t keys[384];
    int n = qz_class_own_keys_list(clsId, keys, 384);
    JSValue arr = JS_NewArray(ctx);
    int64_t recv = ((int64_t)0x7FFE << 48) | (uint32_t)clsId;
    uint32_t outLen = 0;
    for (int i = 0; i < n; i++) {
        if (keys[i].is_sym) continue;
        qz_clsprop_t *p = qz_clsprop_own_live(clsId, keys[i].sid);
        if (!p || !p->e) continue;
        int found = 0;
        int64_t raw = qz_class_get_prop(ctx, clsId, keys[i].sid, recv, &found);
        JSValue v = found ? qz_tojs(ctx, raw) : JS_UNDEFINED;
        if (entries) {
            JSValue pair = JS_NewArray(ctx);
            JS_SetPropertyUint32(ctx, pair, 0, qz_class_key_to_js(ctx, keys[i]));
            JS_SetPropertyUint32(ctx, pair, 1, v);
            JS_SetPropertyUint32(ctx, arr, outLen++, pair);
        } else {
            JS_SetPropertyUint32(ctx, arr, outLen++, v);
        }
    }
    return arr;
}
static JSValue qz_class_gopds_obj(JSContext *ctx, int32_t clsId)
{
    qz_ckey_t keys[384];
    int n = qz_class_own_keys_list(clsId, keys, 384);
    JSValue out = JS_NewObject(ctx);
    for (int i = 0; i < n; i++) {
        int found = 0;
        JSValue d = qz_class_desc_obj(ctx, clsId, keys[i].sid, &found);
        if (!found) { JS_FreeValue(ctx, d); continue; }
        JSValue kv = qz_class_key_to_js(ctx, keys[i]);
        JSAtom a = JS_ValueToAtom(ctx, kv);
        if (a != JS_ATOM_NULL) { JS_SetProperty(ctx, out, a, d); JS_FreeAtom(ctx, a); d = JS_UNDEFINED; }
        JS_FreeValue(ctx, kv);
        JS_FreeValue(ctx, d);
    }
    return out;
}
static void qz_class_assign_into(JSContext *ctx, int64_t dst, int32_t srcClsId)
{
    qz_ckey_t keys[384];
    int n = qz_class_own_keys_list(srcClsId, keys, 384);
    int32_t dstCls = qz_clsvalue_of(dst);
    uint32_t doff = 0;
    int dstMem = dstCls < 0 && qz_mem_block_of(dst, &doff);
    JSValue djs = JS_UNDEFINED;
    if (dstCls < 0 && !dstMem) djs = qz_tojs(ctx, dst);
    int64_t recv = ((int64_t)0x7FFE << 48) | (uint32_t)srcClsId;
    for (int i = 0; i < n; i++) {
        qz_clsprop_t *p = qz_clsprop_own_live(srcClsId, keys[i].sid);
        if (!p || !p->e) continue;
        int found = 0;
        int64_t raw = qz_class_get_prop(ctx, srcClsId, keys[i].sid, recv, &found);
        if (!found) raw = QZ_UNDEF_HANDLE;
        if (dstCls >= 0) {
            qz_class_set_static_impl(ctx, dstCls, qz_clsprop_norm_sid(keys[i].sid), raw, 1);
            continue;
        }
        JSValue kv = qz_class_key_to_js(ctx, keys[i]);
        JSValue v = qz_tojs(ctx, raw);
        if (dstMem) {
            JSAtom a = JS_ValueToAtom(ctx, kv);
            if (a != JS_ATOM_NULL) { qz_mem_assign_atom(ctx, dst, doff, a, v); JS_FreeAtom(ctx, a); }
        } else if (JS_IsObject(djs)) {
            JSAtom a = JS_ValueToAtom(ctx, kv);
            if (a != JS_ATOM_NULL) { JS_SetProperty(ctx, djs, a, v); JS_FreeAtom(ctx, a); }
        }
        JS_FreeValue(ctx, kv);
        JS_FreeValue(ctx, v);
    }
    JS_FreeValue(ctx, djs);
}
static int qz_cls_desc_bool(JSContext *ctx, JSValue desc, const char *name)
{
    JSValue v = qz_desc_get(ctx, desc, name);
    int b = JS_ToBool(ctx, v);
    JS_FreeValue(ctx, v);
    return b > 0;
}
static int qz_cls_desc_same(JSContext *ctx, JSValue a, JSValue b)
{
    return JS_IsSameValue(ctx, a, b) ? 1 : 0;
}
static int qz_class_define_raw(JSContext *ctx, int32_t clsId, JSValue key, JSValue desc)
{
    if (!qz_desc_syntax_ok(ctx, desc)) return 2;
    int32_t rawSid = qz_class_key_sid(ctx, clsId, key);
    if (rawSid == -1) return 2;
    if (qz_class_name_internal(rawSid)) return 2;
    int32_t sid = qz_clsprop_norm_sid(rawSid);
    qz_clsstate_t *st = qz_clsstate_of(clsId);
    qz_clsprop_t *cur = qz_clsprop_lookup(clsId, sid, 1);
    int curLive = cur && cur->kind != 0;
    int hasV = qz_desc_has(ctx, desc, "value");
    int hasW = qz_desc_has(ctx, desc, "writable");
    int hasG = qz_desc_has(ctx, desc, "get");
    int hasS = qz_desc_has(ctx, desc, "set");
    int hasE = qz_desc_has(ctx, desc, "enumerable");
    int hasC = qz_desc_has(ctx, desc, "configurable");
    int accReq = hasG || hasS, dataReq = hasV || hasW;
    if (!curLive) {
        if (st && (st->nonext || st->sealed || st->frozen)) return 1;
    } else if (!cur->c) {
        if (hasC && qz_cls_desc_bool(ctx, desc, "configurable")) return 1;
        if (hasE && (qz_cls_desc_bool(ctx, desc, "enumerable") ? 1 : 0) != (cur->e ? 1 : 0)) return 1;
        if (accReq && cur->kind != 2) return 1;
        if (dataReq && cur->kind != 1) return 1;
        if (cur->kind == 2) {
            if (hasG) {
                JSValue gv = qz_desc_get(ctx, desc, "get");
                JSValue cg = qz_clsprop_get_fn(ctx, clsId, cur, 0);
                int same = qz_cls_desc_same(ctx, gv, cg);
                JS_FreeValue(ctx, gv); JS_FreeValue(ctx, cg);
                if (!same) return 1;
            }
            if (hasS) {
                JSValue sv = qz_desc_get(ctx, desc, "set");
                JSValue cs = qz_clsprop_get_fn(ctx, clsId, cur, 1);
                int same = qz_cls_desc_same(ctx, sv, cs);
                JS_FreeValue(ctx, sv); JS_FreeValue(ctx, cs);
                if (!same) return 1;
            }
        } else if (!cur->w) {
            if (hasW && qz_cls_desc_bool(ctx, desc, "writable")) return 1;
            if (hasV) {
                JSValue vv = qz_desc_get(ctx, desc, "value");
                JSValue cv = qz_clsprop_value_js(ctx, clsId, cur);
                int same = qz_cls_desc_same(ctx, vv, cv);
                JS_FreeValue(ctx, vv); JS_FreeValue(ctx, cv);
                if (!same) return 1;
            }
        }
    }
    int kind = accReq ? 2 : dataReq ? 1 : (curLive ? cur->kind : 1);
    int e = hasE ? qz_cls_desc_bool(ctx, desc, "enumerable") : (curLive ? cur->e : 0);
    int c = hasC ? qz_cls_desc_bool(ctx, desc, "configurable") : (curLive ? cur->c : 0);
    if (!cur) cur = qz_clsprop_add(clsId, sid);
    if (!cur) return 1;
    if (kind == 2) {
        uint8_t gm = 0, sm = 0;
        int64_t getRef = 0, setRef = 0;
        if (hasG) {
            JSValue gv = qz_desc_get(ctx, desc, "get");
            if (!JS_IsUndefined(gv)) getRef = qz_acc_ref_from_js(ctx, gv);
            JS_FreeValue(ctx, gv);
        } else if (curLive && cur->kind == 2) { gm = cur->gm; getRef = cur->getRef; }
        if (hasS) {
            JSValue sv = qz_desc_get(ctx, desc, "set");
            if (!JS_IsUndefined(sv)) setRef = qz_acc_ref_from_js(ctx, sv);
            JS_FreeValue(ctx, sv);
        } else if (curLive && cur->kind == 2) { sm = cur->sm; setRef = cur->setRef; }
        cur->kind = 2; cur->w = 0; cur->e = (uint8_t)e; cur->c = (uint8_t)c;
        cur->gm = gm; cur->sm = sm; cur->getRef = getRef; cur->setRef = setRef;
        cur->mslot = 0; cur->intrinsic = 0; cur->raw = QZ_UNDEF_HANDLE;
    } else {
        int w = hasW ? qz_cls_desc_bool(ctx, desc, "writable") : (curLive && cur->kind == 1 ? cur->w : 0);
        int32_t mslot = (curLive && cur->kind == 1) ? cur->mslot : 0;
        uint8_t intrinsic = (curLive && cur->kind == 1) ? cur->intrinsic : 0;
        int64_t raw = (curLive && cur->kind == 1) ? cur->raw : QZ_UNDEF_HANDLE;
        if (hasV) {
            JSValue vv = qz_desc_get(ctx, desc, "value");
            raw = qz_ret(ctx, vv);
            JS_FreeValue(ctx, vv);
            mslot = 0; intrinsic = 0;
        }
        cur->kind = 1; cur->w = (uint8_t)w; cur->e = (uint8_t)e; cur->c = (uint8_t)c;
        cur->gm = cur->sm = 0; cur->getRef = cur->setRef = 0;
        cur->mslot = mslot; cur->intrinsic = intrinsic; cur->raw = raw;
    }
    return 0;
}
static int qz_class_define_props(JSContext *ctx, int32_t clsId, JSValue props)
{
    if (!JS_IsObject(props)) return 2;
    JSPropertyEnum *tab = NULL;
    uint32_t pn = 0;
    if (JS_GetOwnPropertyNames(ctx, &tab, &pn, props,
            JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_ENUM_ONLY) != 0)
        return 2;
    JSValue keys = JS_NewArray(ctx), descs = JS_NewArray(ctx);
    uint32_t cnt = 0;
    int syntax_ok = 1;
    for (uint32_t i = 0; i < pn; i++) {
        JSValue kv = JS_AtomToValue(ctx, tab[i].atom);
        JSValue dv = JS_GetProperty(ctx, props, tab[i].atom);
        if (!qz_desc_syntax_ok(ctx, dv)) {
            JS_FreeValue(ctx, kv); JS_FreeValue(ctx, dv);
            syntax_ok = 0;
            break;
        }
        JS_SetPropertyUint32(ctx, keys, cnt, kv);
        JS_SetPropertyUint32(ctx, descs, cnt, dv);
        cnt++;
    }
    for (uint32_t i = 0; i < pn; i++) JS_FreeAtom(ctx, tab[i].atom);
    js_free(ctx, tab);
    if (!syntax_ok) {
        JS_FreeValue(ctx, keys); JS_FreeValue(ctx, descs);
        return 2;
    }
    int rc = 0;
    for (uint32_t i = 0; i < cnt; i++) {
        JSValue kv = JS_GetPropertyUint32(ctx, keys, i);
        JSValue dv = JS_GetPropertyUint32(ctx, descs, i);
        rc = qz_class_define_raw(ctx, clsId, kv, dv);
        JS_FreeValue(ctx, kv); JS_FreeValue(ctx, dv);
        if (rc != 0) break;
    }
    JS_FreeValue(ctx, keys); JS_FreeValue(ctx, descs);
    return rc;
}
__attribute__((export_name("static_get")))
int64_t qz_guest_static_get(int32_t clsId, int32_t nameStrId)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    int found = 0;
    int64_t recv = ((int64_t)0x7FFE << 48) | (uint32_t)clsId;
    int64_t rv = qz_class_get_prop(ctx, clsId, nameStrId, recv, &found);
    return found ? rv : QZ_UNDEF_HANDLE;
}
__attribute__((export_name("static_get_dyn")))
int64_t qz_guest_static_get_dyn(int64_t clsVal, int32_t nameStrId)
{
    uint64_t u = (uint64_t)clsVal;
    if ((uint16_t)(u >> 48) != 0x7FFE) return QZ_UNDEF_HANDLE;
    JSContext *ctx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
    int found = 0;
    int64_t rv = ctx ? qz_class_get_prop(ctx, (int32_t)(u & 0xFFFFFFFFu), nameStrId, clsVal, &found) : QZ_UNDEF_HANDLE;
    return found ? rv : QZ_UNDEF_HANDLE;
}
__attribute__((export_name("static_set")))
void qz_guest_static_set(int32_t clsId, int32_t nameStrId, int64_t val)
{
    JSContext *ctx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
    qz_class_set_static_impl(ctx, clsId, nameStrId, val, ctx != NULL);
}
__attribute__((export_name("static_set_dyn")))
void qz_guest_static_set_dyn(int64_t clsVal, int32_t nameStrId, int64_t val)
{
    uint64_t u = (uint64_t)clsVal;
    if ((uint16_t)(u >> 48) != 0x7FFE) return;
    qz_guest_static_set((int32_t)(u & 0xFFFFFFFFu), nameStrId, val);
}

static void qz_class_freeze_seal(int32_t clsId, int freeze)
{
    qz_clsstate_load(clsId);
    qz_clsstate_t *s = qz_clsstate_of(clsId);
    if (s) { s->nonext = 1; s->sealed = 1; if (freeze) s->frozen = 1; }
    for (int32_t i = 0; i < g_clsprops_n; i++) {
        qz_clsprop_t *p = &g_clsprops[i];
        if (p->clsId != clsId || p->kind == 0) continue;
        p->c = 0;
        if (freeze && p->kind == 1) p->w = 0;
    }
}
__attribute__((export_name("statics_ready")))
int32_t qz_guest_statics_ready(int32_t clsId)
{
    for (int32_t i = 0; i < g_clsstates_n; i++)
        if (g_clsstates[i].clsId == clsId) return g_clsstates[i].ready ? 1 : 0;
    return 0;
}

__attribute__((export_name("statics_has")))
int32_t qz_guest_statics_has(int32_t clsId, int32_t nameStrId)
{
    qz_clsprop_t *p = qz_clsprop_own_live(clsId, nameStrId);
    return p && p->kind == 1 && p->mslot == 0 && p->intrinsic == 0 ? 1 : 0;
}

/* statics_mark(clsId)：标记该类静态已初始化。 */
__attribute__((export_name("statics_mark")))
void qz_guest_statics_mark(int32_t clsId)
{
    qz_clsstate_t *s = qz_clsstate_of(clsId);
    if (s) s->ready = 1;
}

/* obj_accessor(obj, nameStrId, getClo, setClo)：defineProperty / 字面量访问器。
 * 参数是闭包**句柄**（0x7FFF|off），不是表槽——闭包值由 emitter 在字面量处生成。
 * C 侧无法把 wasm 函数包成 JSFunction，故登记到 g_accs 由 prop_get/prop_set
 * 自行分派。签名按契约面为 void：返回 i64 会让 import 该原语的产物链接期就被引擎
 * 拒绝（"imported function does not match the expected type"，整个模块起不来）。*/
__attribute__((export_name("obj_accessor")))
void qz_guest_obj_accessor(int64_t obj, int32_t nameStrId, int64_t getClo, int64_t setClo)
{
    int32_t k = qz_acc_find(obj, nameStrId);
    if (k < 0) {
        if (g_acc_n >= QZ_ACC_CAP) return;
        k = g_acc_n++;
        g_accs[k].obj = obj;
        g_accs[k].nameId = nameStrId;
    }
    g_accs[k].getClo = getClo;
    g_accs[k].setClo = setClo;
    uint32_t moff = 0;
    if (!qz_mem_block_of(obj, &moff)) {
        JSContext *ctx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
        if (!ctx) return;
        size_t nlen = 0;
        const char *nm = qz_str_by_id(nameStrId, &nlen);
        if (!nm) return;
        JSValue o = qz_tojs(ctx, obj);
        if (JS_IsObject(o)) {
            JSValue gv = (((uint64_t)getClo >> 48) == 0x7FFF)
                ? qz_closure_materialize(ctx, (uint32_t)getClo) : JS_UNDEFINED;
            JSValue sv = (((uint64_t)setClo >> 48) == 0x7FFF)
                ? qz_closure_materialize(ctx, (uint32_t)setClo) : JS_UNDEFINED;
            JSAtom a = JS_NewAtomLen(ctx, nm, nlen);
            if (a != JS_ATOM_NULL) {
                if (JS_DefinePropertyGetSet(ctx, o, a, gv, sv,
                        JS_PROP_ENUMERABLE | JS_PROP_CONFIGURABLE) < 0)
                    JS_FreeValue(ctx, JS_GetException(ctx));
                JS_FreeAtom(ctx, a);
            } else {
                JS_FreeValue(ctx, gv);
                JS_FreeValue(ctx, sv);
            }
        }
        JS_FreeValue(ctx, o);
    }
}

/* 对象字面量方法：内存块 POJO 把闭包写入字段槽，由 method_call 的字段闭包分支
 * 带 receiver 调；宿主对象则物化为 JS 函数存属性。`const f = o.m; f()` 由 call_value 调。*/
__attribute__((export_name("object_set_method")))
void qz_guest_object_set_method(int64_t obj, int32_t nameStrId, int64_t slot)
{
    JSContext *ctx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
    if (!ctx) return;
    uint32_t off = 0;
    if (qz_mem_block_of(obj, &off)) {
        if (!qz_slot_write(off, nameStrId, slot))
            qz_set_throw(ctx, JS_NewTypeError(ctx, "对象方法字段未在 fieldMap 登记"));
        return;
    }
    JSValue o = qz_tojs(ctx, obj);
    JSValue k = qz_strval(ctx, nameStrId);
    JSAtom a = JS_ValueToAtom(ctx, k);
    /* 宿主对象属性里存的是 i64 tagged 值;闭包值必须物化成 JS 函数,
     * 否则 `o.m()` 的属性读只拿到数字,method_call 的 JS 回退看不到函数。*/
    JSValue fn = qz_closure_materialize(ctx, (uint32_t)slot);
    JS_SetProperty(ctx, o, a, fn);
    JS_FreeAtom(ctx, a);
    JS_FreeValue(ctx, k);
    JS_FreeValue(ctx, o);
}

__attribute__((export_name("object_set_method_key")))
void qz_guest_object_set_method_key(int64_t obj, int64_t key, int64_t slot)
{
    JSContext *ctx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
    if (!ctx) return;
    JSValue o = qz_tojs(ctx, obj);
    JSValue k = qz_tojs(ctx, key);
    JSAtom a = JS_ValueToAtom(ctx, k);
    if (a != JS_ATOM_NULL) {
        JSValue fn = qz_closure_materialize(ctx, (uint32_t)slot);
        if (JS_SetProperty(ctx, o, a, fn) < 0) qz_set_throw(ctx, JS_GetException(ctx));
        JS_FreeAtom(ctx, a);
    }
    JS_FreeValue(ctx, k);
    JS_FreeValue(ctx, o);
}

/* ── M6b: 内建全局分派（builtin 系列 + instanceof 内建） ─────────────
 * 名字 → globalThis 上的值。点号名（Math.floor / Symbol.for / JSON.stringify）
 * 沿 globalThis 逐段解析；构造函数名直接取 globalThis。*/

/* 内建常量表：非全局对象的常量值（与 qzvm.js BUILTIN_CONSTS 对齐）。*/
static const struct { const char *name; const char *lit; } QZ_CONSTS[] = {
    { "NaN", "NaN" }, { "Infinity", "Infinity" }, { "undefined", "undefined" },
    { "Number.MAX_SAFE_INTEGER", "9007199254740991" },
    { "Number.MIN_SAFE_INTEGER", "-9007199254740991" },
    { "Number.MAX_VALUE", "1.7976931348623157e308" },
    { "Number.MIN_VALUE", "5e-324" },
    { "Number.EPSILON", "2.220446049250313e-16" },
    { "Number.POSITIVE_INFINITY", "Infinity" },
    { "Number.NEGATIVE_INFINITY", "-Infinity" },
    { "Number.NaN", "NaN" },
    { "Math.PI", "3.141592653589793" },
    { "Math.E", "2.718281828459045" },
    { "Math.LN2", "0.6931471805599453" },
    { "Math.LN10", "2.302585092994046" },
    { "Math.LOG2E", "1.4426950408889634" },
    { "Math.LOG10E", "0.4342944819032518" },
    { "Math.SQRT2", "1.4142135623730951" },
    { "Math.SQRT1_2", "0.7071067811865476" },
};

/* 固定元数的内建函数：调用点按此裁剪实参（其余按调用点给的 n）。*/
static const struct { const char *name; int arity; } QZ_ARITY[] = {
    { "Math.log2", 1 }, { "Math.log10", 1 }, { "Math.atan2", 2 },
    { "Date.now", 0 }, { "Date.parse", 1 },
};

static JSValue qz_global_path(JSContext *ctx, const char *name)
{
    JSValue cur = JS_GetGlobalObject(ctx);
    const char *p = name;
    while (*p) {
        const char *dot = strchr(p, '.');
        size_t len = dot ? (size_t)(dot - p) : strlen(p);
        char seg[128];
        if (len >= sizeof(seg)) { JS_FreeValue(ctx, cur); return JS_UNDEFINED; }
        memcpy(seg, p, len); seg[len] = '\0';
        JSValue nxt = JS_GetPropertyStr(ctx, cur, seg);
        JS_FreeValue(ctx, cur);
        if (JS_IsUndefined(nxt) || JS_IsException(nxt)) return nxt;
        cur = nxt;
        if (!dot) break;
        p = dot + 1;
    }
    return cur;
}

static int qz_arity_of(const char *name)
{
    for (size_t i = 0; i < sizeof(QZ_ARITY) / sizeof(QZ_ARITY[0]); i++)
        if (strcmp(QZ_ARITY[i].name, name) == 0) return QZ_ARITY[i].arity;
    return -1;
}

static JSValue qz_const_lookup(JSContext *ctx, const char *name, int *found)
{
    for (size_t i = 0; i < sizeof(QZ_CONSTS) / sizeof(QZ_CONSTS[0]); i++) {
        if (strcmp(QZ_CONSTS[i].name, name) != 0) continue;
        *found = 1;
        return JS_Eval(ctx, QZ_CONSTS[i].lit, strlen(QZ_CONSTS[i].lit), "<const>", JS_EVAL_TYPE_GLOBAL);
    }
    *found = 0;
    return JS_UNDEFINED;
}

/* 名字 → 内建值（含符号/原型对象等）。未知名返回 JS_UNDEFINED。*/
static JSValue qz_builtin_lookup(JSContext *ctx, const char *name)
{
    int found = 0;
    JSValue v = qz_const_lookup(ctx, name, &found);
    if (found) return v;
    v = qz_global_path(ctx, name);
    return v;
}

/* 内建值作 i64：函数/对象 → 宿主句柄 0x7FFD（与宿主档 tagHandle 同 tag——
 * 否则 `const C = Map; new C()` 的 C 落 0x7FF9（POJO 物化副本，丢构造语义）；
 * 数字/字符串/布尔等原始值 → qz_ret 保持原 tag）。 */
static int64_t qz_builtin_val_handle(JSContext *ctx, JSValue v)
{
    int tag = JS_VALUE_GET_NORM_TAG(v);
    if (tag == JS_TAG_OBJECT) return qz_host_obj_handle(ctx, v);   /* 取所有权 */
    int64_t out = qz_ret(ctx, v);
    JS_FreeValue(ctx, v);
    return out;
}

__attribute__((export_name("builtin_value")))
int64_t qz_guest_builtin_value(int32_t id)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    size_t len = 0;
    const char *name = qz_str_by_id(id, &len);
    if (!name || len >= 128) return 0;
    char nm[128];
    memcpy(nm, name, len); nm[len] = '\0';
    JSValue v = qz_builtin_lookup(ctx, nm);
    if (JS_IsUndefined(v) || JS_IsException(v)) { JS_FreeValue(ctx, v); return ((int64_t)0x7FF9 << 48); }   /* 与宿主档一致：缺失 → undefined 句柄 */
    return qz_builtin_val_handle(ctx, v);
}

__attribute__((export_name("builtin_fn")))
int64_t qz_guest_builtin_fn(int32_t id)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    size_t len = 0;
    const char *name = qz_str_by_id(id, &len);
    if (!name || len >= 128) return 0;
    char nm[128];
    memcpy(nm, name, len); nm[len] = '\0';
    JSValue v = qz_builtin_lookup(ctx, nm);
    if (!JS_IsFunction(ctx, v)) {
        /* 宿主档：throw new Error("builtin_fn: 非函数 …") → loud，不静默 undefined */
        JS_FreeValue(ctx, v);
        JS_ThrowReferenceError(ctx, "builtin_fn: 非函数 %s", nm);
        JSValue ex = JS_GetException(ctx);
        if (!JS_IsException(ex)) qz_set_throw(ctx, ex);
        else JS_FreeValue(ctx, ex);
        return ((int64_t)0x7FF9 << 48);
    }
    return qz_builtin_val_handle(ctx, v);
}

__attribute__((export_name("builtin_member")))
int64_t qz_guest_builtin_member(int32_t id)
{
    return qz_guest_builtin_value(id);   /* 成员当作值读：同一查找路径 */
}

/* 规范「无 [[Call]]」的内建构造器：普通调用必须 TypeError（对齐 V8/oracle 文案
 * 「Constructor X requires 'new'」）。new 形态由发射端走 qz.new_builtin，不经此判。*/

/* ES 规范「无 [[Call]]」的构造器（Map/Set/WeakMap/WeakSet/Proxy）：普通调用必须
 * TypeError，与 V8/宿主档一致。`new C()` 走 ctag==-1（发射期分派）不受此限。 */
static int qz_is_require_new_name(const char *nm)
{
    static const char *const k[] = { "Map", "Set", "WeakMap", "WeakSet", "WeakRef", "FinalizationRegistry", "Proxy" };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++)
        if (!strcmp(nm, k[i])) return 1;
    return 0;
}

static int qz_desc_has(JSContext *ctx, JSValue obj, const char *prop)
{
    JSAtom a = JS_NewAtom(ctx, prop);
    int h = JS_HasProperty(ctx, obj, a);
    JS_FreeAtom(ctx, a);
    return h > 0;
}

static JSValue qz_desc_get(JSContext *ctx, JSValue obj, const char *prop)
{
    JSAtom a = JS_NewAtom(ctx, prop);
    JSValue v = JS_GetProperty(ctx, obj, a);
    JS_FreeAtom(ctx, a);
    return v;
}

/* ToPropertyDescriptor 的语法结构检查（Object.defineProperties 需先转换全部描述符再定义）。 */
static int qz_desc_syntax_ok(JSContext *ctx, JSValue desc)
{
    if (!JS_IsObject(desc)) return 0;
    int hg = qz_desc_has(ctx, desc, "get"), hs = qz_desc_has(ctx, desc, "set");
    int hv = qz_desc_has(ctx, desc, "value"), hw = qz_desc_has(ctx, desc, "writable");
    if ((hg || hs) && (hv || hw)) return 0;
    if (hg) {
        JSValue gv = qz_desc_get(ctx, desc, "get");
        int bad = !JS_IsUndefined(gv) && !JS_IsFunction(ctx, gv);
        JS_FreeValue(ctx, gv);
        if (bad) return 0;
    }
    if (hs) {
        JSValue sv = qz_desc_get(ctx, desc, "set");
        int bad = !JS_IsUndefined(sv) && !JS_IsFunction(ctx, sv);
        JS_FreeValue(ctx, sv);
        if (bad) return 0;
    }
    return 1;
}

static int qz_mem_define_sym_acc(JSContext *ctx, uint32_t off, JSValue key, JSValue desc)
{
    if (!JS_IsObject(desc)) return 2;
    int hasG = qz_desc_has(ctx, desc, "get");
    int hasS = qz_desc_has(ctx, desc, "set");
    int hasV = qz_desc_has(ctx, desc, "value");
    int hasW = qz_desc_has(ctx, desc, "writable");
    if ((hasG || hasS) && (hasV || hasW)) return 2;
    if (!hasG && !hasS) return -1;
    int64_t newG = 0, newS = 0;
    if (hasG) {
        JSValue gv = qz_desc_get(ctx, desc, "get");
        if (!JS_IsUndefined(gv)) {
            if (!JS_IsFunction(ctx, gv)) { JS_FreeValue(ctx, gv); return 2; }
            newG = qz_acc_ref_from_js(ctx, gv);
        }
        JS_FreeValue(ctx, gv);
    }
    if (hasS) {
        JSValue sv = qz_desc_get(ctx, desc, "set");
        if (!JS_IsUndefined(sv)) {
            if (!JS_IsFunction(ctx, sv)) { JS_FreeValue(ctx, sv); return 2; }
            newS = qz_acc_ref_from_js(ctx, sv);
        }
        JS_FreeValue(ctx, sv);
    }
    int hasE = qz_desc_has(ctx, desc, "enumerable");
    int hasC = qz_desc_has(ctx, desc, "configurable");
    int e = 0, c = 0;
    if (hasE) { JSValue tv = qz_desc_get(ctx, desc, "enumerable"); e = JS_ToBool(ctx, tv) > 0; JS_FreeValue(ctx, tv); }
    if (hasC) { JSValue tv = qz_desc_get(ctx, desc, "configurable"); c = JS_ToBool(ctx, tv) > 0; JS_FreeValue(ctx, tv); }
    qz_sym_state_t st; qz_symprop_state(off, key, &st);
    if (!st.exists) {
        if (qz_pojo_flags(off) & QZ_POJO_NONEXT) return 1;
        if (!hasE) e = 0;
        if (!hasC) c = 0;
    } else {
        if (!st.configurable) {
            if (hasC && c) return 1;
            if (hasE && e != st.enumerable) return 1;
            if (!st.is_acc) return 1;
            if (hasG && newG != st.get_clo) return 1;
            if (hasS && newS != st.set_clo) return 1;
        }
        if (!hasE) e = st.enumerable;
        if (!hasC) c = st.configurable;
    }
    int64_t gref = hasG ? newG : (st.exists && st.is_acc ? st.get_clo : 0);
    int64_t sref = hasS ? newS : (st.exists && st.is_acc ? st.set_clo : 0);
    qz_symprop_t *m = qz_symprop_upsert(ctx, off, key);
    if (!m) return 1;
    m->is_acc = 1; m->get_clo = gref; m->set_clo = sref;
    m->enumerable = e; m->writable = 0; m->configurable = c;
    m->val = (int64_t)0x7FF9000000000000ULL;
    return 0;
}

static int qz_mem_define_sym_data(JSContext *ctx, uint32_t off, JSValue key, JSValue desc)
{
    if (!JS_IsObject(desc)) return 2;
    if (qz_desc_has(ctx, desc, "get") || qz_desc_has(ctx, desc, "set")) return 2;
    int hasW = qz_desc_has(ctx, desc, "writable");
    int hasE = qz_desc_has(ctx, desc, "enumerable");
    int hasC = qz_desc_has(ctx, desc, "configurable");
    int hasV = qz_desc_has(ctx, desc, "value");
    int w = 0, e = 0, c = 0;
    if (hasW) { JSValue tv = qz_desc_get(ctx, desc, "writable"); w = JS_ToBool(ctx, tv) > 0; JS_FreeValue(ctx, tv); }
    if (hasE) { JSValue tv = qz_desc_get(ctx, desc, "enumerable"); e = JS_ToBool(ctx, tv) > 0; JS_FreeValue(ctx, tv); }
    if (hasC) { JSValue tv = qz_desc_get(ctx, desc, "configurable"); c = JS_ToBool(ctx, tv) > 0; JS_FreeValue(ctx, tv); }
    JSValue newValJs = JS_UNDEFINED;
    if (hasV) {
        newValJs = qz_desc_get(ctx, desc, "value");
        if (JS_IsException(newValJs)) { JS_FreeValue(ctx, JS_GetException(ctx)); return 2; }
    }
    qz_sym_state_t st; qz_symprop_state(off, key, &st);
    if (!st.exists) {
        if (qz_pojo_flags(off) & QZ_POJO_NONEXT) { JS_FreeValue(ctx, newValJs); return 1; }
        if (!hasW) w = 0; if (!hasE) e = 0; if (!hasC) c = 0;
    } else {
        if (!st.configurable) {
            if (hasC && c) { JS_FreeValue(ctx, newValJs); return 1; }
            if (hasE && e != st.enumerable) { JS_FreeValue(ctx, newValJs); return 1; }
            if (st.is_acc) {
                if (hasV || hasW) { JS_FreeValue(ctx, newValJs); return 1; }
            } else if (!st.writable) {
                if (hasW && w) { JS_FreeValue(ctx, newValJs); return 1; }
                if (hasV) {
                    JSValue ov = qz_tojs(ctx, st.val);
                    int same = JS_IsSameValue(ctx, newValJs, ov);
                    JS_FreeValue(ctx, ov);
                    if (!same) { JS_FreeValue(ctx, newValJs); return 1; }
                }
            }
        }
        if (!hasW) w = st.is_acc ? 0 : st.writable;
        if (!hasE) e = st.enumerable;
        if (!hasC) c = st.configurable;
    }
    if (st.exists && st.is_acc && !hasV && !hasW) {
        qz_symprop_t *m = qz_symprop_upsert(ctx, off, key);
        JS_FreeValue(ctx, newValJs);
        if (!m) return 1;
        m->enumerable = e; m->configurable = c;
        return 0;
    }
    int64_t newVal = (int64_t)0x7FF9000000000000ULL;
    if (hasV) newVal = qz_ret(ctx, newValJs);
    else if (st.exists && !st.is_acc) newVal = st.val;
    JS_FreeValue(ctx, newValJs);
    qz_symprop_t *m = qz_symprop_upsert(ctx, off, key);
    if (!m) return 1;
    m->is_acc = 0; m->get_clo = 0; m->set_clo = 0;
    m->enumerable = e; m->writable = w; m->configurable = c;
    m->val = newVal;
    return 0;
}

/* 访问器描述符落块内元数据（getter/setter 存闭包引用）。
 * 返回 0 成功，1 Apply 失败（Object 抛错/Reflect 返回 false），2 语法失败（两者都抛），-1 回落。 */
static int qz_mem_define_acc_js(JSContext *ctx, int64_t target, JSValue key, JSValue desc)
{
    uint32_t off = 0;
    if (!qz_mem_block_of(target, &off)) return -1;
    if (JS_IsSymbol(key)) return qz_mem_define_sym_acc(ctx, off, key, desc);
    if (!JS_IsObject(desc)) return 2;
    int hasG = qz_desc_has(ctx, desc, "get");
    int hasS = qz_desc_has(ctx, desc, "set");
    if (!hasG && !hasS) return -1;
    if (qz_desc_has(ctx, desc, "value") || qz_desc_has(ctx, desc, "writable")) return 2;
    size_t nlen = 0;
    const char *name = JS_ToCStringLen(ctx, &nlen, key);
    if (!name) return 2;
    int64_t newG = 0, newS = 0;
    if (hasG) {
        JSValue gv = qz_desc_get(ctx, desc, "get");
        if (!JS_IsUndefined(gv)) {
            if (!JS_IsFunction(ctx, gv)) { JS_FreeValue(ctx, gv); JS_FreeCString(ctx, name); return 2; }
            newG = qz_acc_ref_from_js(ctx, gv);
        }
        JS_FreeValue(ctx, gv);
    }
    if (hasS) {
        JSValue sv = qz_desc_get(ctx, desc, "set");
        if (!JS_IsUndefined(sv)) {
            if (!JS_IsFunction(ctx, sv)) { JS_FreeValue(ctx, sv); JS_FreeCString(ctx, name); return 2; }
            newS = qz_acc_ref_from_js(ctx, sv);
        }
        JS_FreeValue(ctx, sv);
    }
    int hasE = qz_desc_has(ctx, desc, "enumerable");
    int hasC = qz_desc_has(ctx, desc, "configurable");
    int e = 0, c = 0;
    if (hasE) { JSValue tv = qz_desc_get(ctx, desc, "enumerable"); e = JS_ToBool(ctx, tv) > 0; JS_FreeValue(ctx, tv); }
    if (hasC) { JSValue tv = qz_desc_get(ctx, desc, "configurable"); c = JS_ToBool(ctx, tv) > 0; JS_FreeValue(ctx, tv); }
    qz_mem_state_t st;
    qz_mem_state(ctx, target, off, name, nlen, &st);
    if (!st.exists) {
        if (qz_pojo_flags(off) & QZ_POJO_NONEXT) { JS_FreeCString(ctx, name); return 1; }
        if (!hasE) e = 0;
        if (!hasC) c = 0;
    } else {
        if (!st.configurable) {
            if (hasC && c) { JS_FreeCString(ctx, name); return 1; }
            if (hasE && e != st.enumerable) { JS_FreeCString(ctx, name); return 1; }
            if (!st.is_acc) { JS_FreeCString(ctx, name); return 1; }
            if (st.pm) {
                if (hasG && newG != st.pm->get_clo) { JS_FreeCString(ctx, name); return 1; }
                if (hasS && newS != st.pm->set_clo) { JS_FreeCString(ctx, name); return 1; }
            }
        }
        if (!hasE) e = st.enumerable;
        if (!hasC) c = st.configurable;
    }
    int64_t gref = hasG ? newG : (st.exists && st.is_acc && st.pm ? st.pm->get_clo : 0);
    int64_t sref = hasS ? newS : (st.exists && st.is_acc && st.pm ? st.pm->set_clo : 0);
    int32_t fi = qz_field_index_named(name, nlen);
    int inSlot = 0; uint32_t foff = 0;
    if (fi >= 0) {
        int32_t sz = 0; memcpy(&sz, (const void *)(uintptr_t)(off + 4), 4);
        foff = (uint32_t)(fi + 1) * 8u;
        if (foff + 8u <= (uint32_t)sz) inSlot = 1;
    }
    qz_pmeta_t *m = qz_pmeta_upsert(off, name, nlen);
    if (!m) { JS_FreeCString(ctx, name); return 1; }
    m->is_acc = 1; m->get_clo = gref; m->set_clo = sref;
    m->enumerable = e; m->writable = 0; m->configurable = c;
    m->has_extra = 0; m->val = (int64_t)0x7FF9000000000000ULL;
    m->stack_set = 0;
    if (inSlot) { int64_t u = (int64_t)0x7FF9000000000000ULL; memcpy((void *)(uintptr_t)(off + foff), &u, 8); }
    { JSValue mo = qz_tojs(ctx, target); if (JS_IsObject(mo)) qz_note_key(ctx, mo, name, nlen); JS_FreeValue(ctx, mo); }
    JS_FreeCString(ctx, name);
    return 0;
}

/* Object.defineProperty/defineProperties/Reflect.defineProperty 值描述符落块内内存/元数据。
 * 返回 0 成功，1 Apply 失败，2 语法失败，-1 不适用（非块/符号键）→ 回落原 JS 路径。 */
static int qz_mem_define_data_js(JSContext *ctx, int64_t target, JSValue key, JSValue desc)
{
    uint32_t off = 0;
    if (!qz_mem_block_of(target, &off)) return -1;
    if (JS_IsSymbol(key)) return qz_mem_define_sym_data(ctx, off, key, desc);
    if (!JS_IsObject(desc)) return 2;
    if (qz_desc_has(ctx, desc, "get") || qz_desc_has(ctx, desc, "set")) return 2;
    size_t nlen = 0;
    const char *name = JS_ToCStringLen(ctx, &nlen, key);
    if (!name) return 2;
    int hasW = qz_desc_has(ctx, desc, "writable");
    int hasE = qz_desc_has(ctx, desc, "enumerable");
    int hasC = qz_desc_has(ctx, desc, "configurable");
    int hasV = qz_desc_has(ctx, desc, "value");
    int w = 0, e = 0, c = 0;
    if (hasW) { JSValue tv = JS_GetPropertyStr(ctx, desc, "writable"); w = JS_ToBool(ctx, tv) > 0; JS_FreeValue(ctx, tv); }
    if (hasE) { JSValue tv = JS_GetPropertyStr(ctx, desc, "enumerable"); e = JS_ToBool(ctx, tv) > 0; JS_FreeValue(ctx, tv); }
    if (hasC) { JSValue tv = JS_GetPropertyStr(ctx, desc, "configurable"); c = JS_ToBool(ctx, tv) > 0; JS_FreeValue(ctx, tv); }
    JSValue newValJs = JS_UNDEFINED;
    if (hasV) {
        newValJs = JS_GetPropertyStr(ctx, desc, "value");
        if (JS_IsException(newValJs)) { JS_FreeValue(ctx, JS_GetException(ctx)); JS_FreeCString(ctx, name); return 2; }
    }
    qz_mem_state_t st;
    qz_mem_state(ctx, target, off, name, nlen, &st);
    if (!st.exists) {
        if (qz_pojo_flags(off) & QZ_POJO_NONEXT) { JS_FreeValue(ctx, newValJs); JS_FreeCString(ctx, name); return 1; }
        if (!hasW) w = 0; if (!hasE) e = 0; if (!hasC) c = 0;
    } else {
        if (!st.configurable) {
            if (hasC && c) { JS_FreeValue(ctx, newValJs); JS_FreeCString(ctx, name); return 1; }
            if (hasE && e != st.enumerable) { JS_FreeValue(ctx, newValJs); JS_FreeCString(ctx, name); return 1; }
            if (st.is_acc) {
                if (hasV || hasW) { JS_FreeValue(ctx, newValJs); JS_FreeCString(ctx, name); return 1; }
            } else if (!st.writable) {
                if (hasW && w) { JS_FreeValue(ctx, newValJs); JS_FreeCString(ctx, name); return 1; }
                if (hasV) {
                    JSValue ov = qz_tojs(ctx, st.val);
                    int same = JS_IsSameValue(ctx, newValJs, ov);
                    JS_FreeValue(ctx, ov);
                    if (!same) { JS_FreeValue(ctx, newValJs); JS_FreeCString(ctx, name); return 1; }
                }
            }
        }
        if (!hasW) w = st.is_acc ? 0 : st.writable;
        if (!hasE) e = st.enumerable;
        if (!hasC) c = st.configurable;
    }
    if (st.exists && st.is_acc && !hasV && !hasW) {
        /* 通用描述符只改 attrs，保留访问器（含隐式 Error stack）。 */
        qz_pmeta_t *m = qz_pmeta_upsert(off, name, nlen);
        if (!m) { JS_FreeValue(ctx, newValJs); JS_FreeCString(ctx, name); return 1; }
        if (m->is_acc == 0) m->is_acc = 2;
        m->enumerable = e; m->writable = 0; m->configurable = c;
        JS_FreeValue(ctx, newValJs);
        JS_FreeCString(ctx, name);
        return 0;
    }
    int64_t newVal = (int64_t)0x7FF9000000000000ULL;
    if (hasV) newVal = qz_ret(ctx, JS_DupValue(ctx, newValJs));
    else if (st.exists && !st.is_acc) newVal = st.val;
    JS_FreeValue(ctx, newValJs);
    int32_t fi = qz_field_index_named(name, nlen);
    int inSlot = 0; uint32_t foff = 0;
    if (fi >= 0) {
        int32_t sz = 0; memcpy(&sz, (const void *)(uintptr_t)(off + 4), 4);
        foff = (uint32_t)(fi + 1) * 8u;
        if (foff + 8u <= (uint32_t)sz) inSlot = 1;
    }
    qz_pmeta_t *m = qz_pmeta_upsert(off, name, nlen);
    if (!m) { JS_FreeCString(ctx, name); return 1; }
    m->enumerable = e; m->writable = w; m->configurable = c;
    m->is_acc = 0; m->get_clo = 0; m->set_clo = 0;
    m->stack_set = 0;
    if (inSlot) {
        memcpy((void *)(uintptr_t)(off + foff), &newVal, 8);
        m->has_extra = 0;
    } else {
        m->has_extra = 1; m->val = newVal;
    }
    {   /* 键序登记 + 刷新镜像缓存 */
        JSValue mo = qz_tojs(ctx, target);
        if (JS_IsObject(mo)) qz_note_key(ctx, mo, name, nlen);
        JS_FreeValue(ctx, mo);
    }
    JS_FreeCString(ctx, name);
    return 0;
}

/* ── Reflect 属性语义（内 module 内存块目标） ─────────────────────────── */
static int32_t qz_acc_find_bytes(int64_t obj, const char *name, size_t nlen)
{
    for (int32_t i = 0; i < g_acc_n; i++) {
        if (g_accs[i].obj != obj) continue;
        size_t l = 0;
        const char *nm = qz_str_by_id(g_accs[i].nameId, &l);
        if (nm && l == nlen && memcmp(nm, name, nlen) == 0) return i;
    }
    return -1;
}

static int32_t qz_sym_meta_sid(JSContext *ctx, JSValue sym)
{
    static const char *names[] = {
        "iterator", "asyncIterator", "toPrimitive", "toStringTag", "hasInstance",
        "isConcatSpreadable", "species", "match", "replace", "search", "split",
        "matchAll", "unscopables"
    };
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue S = JS_GetPropertyStr(ctx, g, "Symbol");
    int32_t out = -1;
    if (JS_IsObject(S)) {
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
            JSValue v = JS_GetPropertyStr(ctx, S, names[i]);
            if (JS_IsStrictEqual(ctx, sym, v)) {
                char buf[64];
                int n = snprintf(buf, sizeof(buf), "@@%s", names[i]);
                if (n > 0 && (size_t)n < sizeof(buf)) out = qz_str_id_of(buf, (size_t)n);
                JS_FreeValue(ctx, v);
                break;
            }
            JS_FreeValue(ctx, v);
        }
    }
    JS_FreeValue(ctx, S);
    JS_FreeValue(ctx, g);
    return out;
}

static int qz_reflect_define_sym_recv(JSContext *ctx, int64_t recv, JSValue key, int64_t val)
{
    uint32_t roff = 0;
    if (!qz_mem_block_of(recv, &roff)) return 0;
    qz_sym_state_t st;
    qz_symprop_state(roff, key, &st);
    if (st.exists) {
        if (st.is_acc || !st.writable) return 0;
        qz_symprop_t *rec = qz_symprop_find(roff, key);
        if (!rec) return 0;
        rec->val = val;
        return 1;
    }
    if (qz_pojo_flags(roff) & (QZ_POJO_FROZEN | QZ_POJO_SEALED | QZ_POJO_NONEXT)) return 0;
    qz_symprop_t *rec = qz_symprop_upsert(ctx, roff, key);
    if (!rec) return 0;
    rec->is_acc = 0; rec->val = val;
    rec->enumerable = 1; rec->writable = 1; rec->configurable = 1;
    return 1;
}

static int qz_reflect_define_str_recv(JSContext *ctx, int64_t recv,
                                      const char *name, size_t nlen, int64_t val)
{
    uint32_t roff = 0;
    if (!qz_mem_block_of(recv, &roff)) return 0;
    qz_mem_state_t st;
    int ex = qz_mem_state(ctx, recv, roff, name, nlen, &st);
    if (ex) {
        if (st.is_acc || !st.writable) return 0;
    } else if (qz_pojo_flags(roff) & (QZ_POJO_FROZEN | QZ_POJO_SEALED | QZ_POJO_NONEXT)) {
        return 0;
    }
    qz_mem_assign_string(ctx, recv, roff, name, nlen, val);
    return 1;
}

static int qz_reflect_set_mem(JSContext *ctx, int64_t target, uint32_t off, JSValue key,
                              int64_t val, int has_recv, int64_t recv)
{
    int is_inst = ((uint16_t)((uint64_t)target >> 48) == 0x7FFE);
    int64_t rh = has_recv ? recv : target;
    if (JS_IsSymbol(key)) {
        qz_sym_state_t st;
        qz_symprop_state(off, key, &st);
        if (st.exists) {
            if (st.is_acc) {
                if (!st.set_clo) return 0;
                qz_symprop_invoke_acc(ctx, rh, qz_symprop_find(off, key), 1, val);
                return 1;
            }
            if (!st.writable) return 0;
            return qz_reflect_define_sym_recv(ctx, rh, key, val);
        }
        if (is_inst) {
            int32_t sid = qz_sym_meta_sid(ctx, key);
            if (sid >= 0) {
                int32_t cid = 0;
                memcpy(&cid, (const void *)(uintptr_t)off, 4);
                int found = 0;
                int32_t slot = qz_clsmeta_accessor_chain(cid, sid, 1, &found);
                if (found) {
                    if (slot > 0) { qz_cls_invoke_setter(ctx, slot, rh, val); return 1; }
                    return 0;
                }
                int32_t mn = 0;
                int32_t mslot = qz_clsmeta_method_chain(cid, sid, &mn, NULL);
                if (mslot) return qz_reflect_define_sym_recv(ctx, rh, key, val);
            }
        }
        return qz_reflect_define_sym_recv(ctx, rh, key, val);
    }
    size_t nlen = 0;
    const char *name = JS_ToCStringLen(ctx, &nlen, key);
    if (!name) { JS_FreeValue(ctx, JS_GetException(ctx)); return 0; }
    int result = 0;
    int32_t sid = qz_str_id_of(name, nlen);
    if (is_inst && nlen == 5 && !memcmp(name, "stack", 5) && qz_err_stack_active(off)) {
        qz_err_stack_set_tagged(off, val);
        result = 1;
        goto done;
    }
    {
        int32_t ai = qz_acc_find_bytes(target, name, nlen);
        if (ai >= 0) {
            int64_t sclo = g_accs[ai].setClo;
            if (!sclo) result = 0;
            else {
                qz_guest_closure_call(sclo, val, 0, 0, 0, QZ_UNDEF_HANDLE, rh);
                result = 1;
            }
            goto done;
        }
    }
    {
        qz_mem_state_t st;
        int ex = qz_mem_state(ctx, target, off, name, nlen, &st);
        if (ex) {
            if (st.is_acc) {
                if (!st.pm || !st.pm->set_clo) result = 0;
                else { qz_pmeta_invoke_acc(ctx, rh, st.pm, 1, val); result = 1; }
            } else if (!st.writable) {
                result = 0;
            } else {
                result = qz_reflect_define_str_recv(ctx, rh, name, nlen, val);
            }
            goto done;
        }
    }
    if (is_inst && sid >= 0) {
        int32_t cid = 0;
        memcpy(&cid, (const void *)(uintptr_t)off, 4);
        int found = 0;
        int32_t slot = qz_clsmeta_accessor_chain(cid, sid, 1, &found);
        if (found) {
            if (slot > 0) { qz_cls_invoke_setter(ctx, slot, rh, val); result = 1; }
            else result = 0;
            goto done;
        }
        int32_t mn = 0;
        int32_t mslot = qz_clsmeta_method_chain(cid, sid, &mn, NULL);
        if (mslot) { result = qz_reflect_define_str_recv(ctx, rh, name, nlen, val); goto done; }
    }
    result = qz_reflect_define_str_recv(ctx, rh, name, nlen, val);
done:
    JS_FreeCString(ctx, name);
    return result;
}

static int64_t qz_reflect_get_mem(JSContext *ctx, int64_t target, uint32_t off, JSValue key,
                                  int has_recv, int64_t recv, int *handled)
{
    *handled = 0;
    int is_inst = ((uint16_t)((uint64_t)target >> 48) == 0x7FFE);
    int64_t rh = has_recv ? recv : target;
    if (JS_IsSymbol(key)) {
        qz_sym_state_t st;
        qz_symprop_state(off, key, &st);
        if (st.exists) {
            *handled = 1;
            if (st.is_acc) return st.get_clo ? qz_symprop_invoke_acc(ctx, rh, qz_symprop_find(off, key), 0, 0) : QZ_UNDEF_HANDLE;
            return st.val;
        }
        if (is_inst) {
            int32_t sid = qz_sym_meta_sid(ctx, key);
            if (sid >= 0) {
                int32_t cid = 0;
                memcpy(&cid, (const void *)(uintptr_t)off, 4);
                int found = 0;
                int32_t slot = qz_clsmeta_accessor_chain(cid, sid, 0, &found);
                if (found) {
                    *handled = 1;
                    return slot > 0 ? ((qz_cls_fn)(uintptr_t)(uint32_t)slot)(rh, 0, 0, 0, 0) : QZ_UNDEF_HANDLE;
                }
                int32_t mn = 0;
                int32_t mslot = qz_clsmeta_method_chain(cid, sid, &mn, NULL);
                if (mslot) {
                    *handled = 1;
                    qz_set_throw(ctx, JS_NewTypeError(ctx, "C 档提取实例方法作值暂不支持"));
                    return QZ_UNDEF_HANDLE;
                }
            }
        }
        return QZ_UNDEF_HANDLE;
    }
    size_t nlen = 0;
    const char *name = JS_ToCStringLen(ctx, &nlen, key);
    if (!name) { JS_FreeValue(ctx, JS_GetException(ctx)); return QZ_UNDEF_HANDLE; }
    int32_t sid = qz_str_id_of(name, nlen);
    {
        int32_t ai = qz_acc_find_bytes(target, name, nlen);
        if (ai >= 0) {
            *handled = 1;
            int64_t gclo = g_accs[ai].getClo;
            JS_FreeCString(ctx, name);
            return gclo ? qz_guest_closure_call(gclo, 0, 0, 0, 0, QZ_UNDEF_HANDLE, rh) : QZ_UNDEF_HANDLE;
        }
    }
    if (is_inst && nlen == 5 && !memcmp(name, "stack", 5) && qz_err_stack_active(off)) {
        *handled = 1;
        JSValue sv = qz_err_stack_get_js(ctx, off);
        int64_t r = qz_ret(ctx, sv);
        JS_FreeValue(ctx, sv);
        JS_FreeCString(ctx, name);
        return r;
    }
    {
        qz_mem_state_t st;
        if (qz_mem_state(ctx, target, off, name, nlen, &st)) {
            *handled = 1;
            int64_t r = QZ_UNDEF_HANDLE;
            if (st.is_acc) {
                if (st.pm && st.pm->get_clo) r = qz_pmeta_invoke_acc(ctx, rh, st.pm, 0, 0);
            } else {
                r = st.val;
            }
            JS_FreeCString(ctx, name);
            return r;
        }
    }
    if (is_inst) {
        int32_t cid = 0;
        memcpy(&cid, (const void *)(uintptr_t)off, 4);
        if (sid >= 0) {
            if (nlen == 11 && !memcmp(name, "constructor", 11)) {
                *handled = 1;
                JS_FreeCString(ctx, name);
                return qz_guest_class_value(cid);
            }
            int found = 0;
            int32_t slot = qz_clsmeta_accessor_chain(cid, sid, 0, &found);
            if (found) {
                *handled = 1;
                JS_FreeCString(ctx, name);
                return slot > 0 ? ((qz_cls_fn)(uintptr_t)(uint32_t)slot)(rh, 0, 0, 0, 0) : QZ_UNDEF_HANDLE;
            }
            int32_t mn = 0;
            int32_t mslot = qz_clsmeta_method_chain(cid, sid, &mn, NULL);
            if (mslot) {
                *handled = 1;
                JS_FreeCString(ctx, name);
                qz_set_throw(ctx, JS_NewTypeError(ctx, "C 档提取实例方法作值暂不支持"));
                return QZ_UNDEF_HANDLE;
            }
        }
        const char *ebp = qz_clsmeta_err_builtin(cid);
        if (ebp) {
            if (nlen == 4 && !memcmp(name, "name", 4)) {
                *handled = 1;
                JS_FreeCString(ctx, name);
                return qz_ret(ctx, JS_NewString(ctx, ebp));
            }
            if (nlen == 7 && !memcmp(name, "message", 7)) {
                *handled = 1;
                JS_FreeCString(ctx, name);
                return qz_ret(ctx, JS_NewString(ctx, ""));
            }
        }
    }
    JS_FreeCString(ctx, name);
    return QZ_UNDEF_HANDLE;
}

static int qz_reflect_has_mem(JSContext *ctx, int64_t target, uint32_t off, JSValue key)
{
    int is_inst = ((uint16_t)((uint64_t)target >> 48) == 0x7FFE);
    if (JS_IsSymbol(key)) {
        qz_sym_state_t st;
        if (qz_symprop_state(off, key, &st), st.exists) return 1;
        if (is_inst) {
            int32_t sid = qz_sym_meta_sid(ctx, key);
            if (sid >= 0) {
                int32_t cid = 0;
                memcpy(&cid, (const void *)(uintptr_t)off, 4);
                int found = 0;
                (void)qz_clsmeta_accessor_chain(cid, sid, 0, &found);
                if (found) return 1;
                int32_t mn = 0;
                if (qz_clsmeta_method_chain(cid, sid, &mn, NULL)) return 1;
            }
        }
        return 0;
    }
    size_t nlen = 0;
    const char *name = JS_ToCStringLen(ctx, &nlen, key);
    if (!name) { JS_FreeValue(ctx, JS_GetException(ctx)); return 0; }
    int hit = 0;
    if (qz_acc_find_bytes(target, name, nlen) >= 0) hit = 1;
    qz_mem_state_t st;
    if (!hit && qz_mem_state(ctx, target, off, name, nlen, &st)) hit = 1;
    if (!hit && is_inst) {
        int32_t cid = 0;
        memcpy(&cid, (const void *)(uintptr_t)off, 4);
        if (nlen == 11 && !memcmp(name, "constructor", 11)) hit = 1;
        int32_t sid = qz_str_id_of(name, nlen);
        if (!hit && sid >= 0) {
            int found = 0;
            (void)qz_clsmeta_accessor_chain(cid, sid, 0, &found);
            if (found) hit = 1;
            int32_t mn = 0;
            if (qz_clsmeta_method_chain(cid, sid, &mn, NULL)) hit = 1;
        }
        const char *ebp = qz_clsmeta_err_builtin(cid);
        if (!hit && ebp) {
            if ((nlen == 4 && !memcmp(name, "name", 4)) ||
                (nlen == 7 && !memcmp(name, "message", 7))) hit = 1;
            if (!hit && nlen == 5 && !memcmp(name, "stack", 5)) {
                JS_FreeCString(ctx, name);
                return 0;   // QuickJS Error.prototype.stack 不应泄漏；自有状态已由 qz_mem_state 判定
            }
        }
    }
    if (!hit) {
        JSValue o = qz_tojs(ctx, target);
        if (JS_IsObject(o)) {
            JSAtom atom = JS_NewAtomLen(ctx, name, nlen);
            if (atom != JS_ATOM_NULL) {
                if (JS_HasProperty(ctx, o, atom) > 0) hit = 1;
                JS_FreeAtom(ctx, atom);
            }
        }
        JS_FreeValue(ctx, o);
    }
    JS_FreeCString(ctx, name);
    return hit;
}

__attribute__((export_name("builtin")))
int64_t qz_guest_builtin(int32_t id, int32_t n, int64_t a0, int64_t a1,
                         int64_t a2, int64_t a3, int64_t ovf)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    size_t len = 0;
    const char *name = qz_str_by_id(id, &len);
    if (!name || len >= 128) return 0;
    char nm[128];
    memcpy(nm, name, len); nm[len] = '\0';

    /* for-in 键：自有 + 原型链可枚举字符串键（宿主 Object.keysIn 同语义）。 */
    if (!strcmp(nm, "Object.keysIn")) {
        JSValue o = qz_tojs(ctx, a0);
        JSValue out = JS_NewArray(ctx);
        uint32_t idx = 0;
        JSValue p = JS_IsObject(o) ? JS_DupValue(ctx, o) : JS_UNDEFINED;
        for (int depth = 0; depth < 64 && JS_IsObject(p); depth++) {
            JSPropertyEnum *tab = NULL; uint32_t pn = 0;
            if (JS_GetOwnPropertyNames(ctx, &tab, &pn, p,
                    JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
                for (uint32_t i = 0; i < pn; i++) {
                    JSValue kv = JS_AtomToValue(ctx, tab[i].atom);
                    int dup = 0;
                    for (uint32_t j = 0; j < idx && !dup; j++) {
                        JSValue prev = JS_GetPropertyUint32(ctx, out, j);
                        if (JS_IsSameValue(ctx, prev, kv)) dup = 1;
                        JS_FreeValue(ctx, prev);
                    }
                    if (dup) JS_FreeValue(ctx, kv);
                    else JS_SetPropertyUint32(ctx, out, idx++, kv);
                    JS_FreeAtom(ctx, tab[i].atom);
                }
                js_free(ctx, tab);
            }
            JSValue next = JS_GetPrototype(ctx, p);
            JS_FreeValue(ctx, p);
            if (JS_IsException(next)) { JS_FreeValue(ctx, next); p = JS_UNDEFINED; break; }
            p = next;
        }
        JS_FreeValue(ctx, p);
        JS_FreeValue(ctx, o);
        int64_t r = qz_ret(ctx, out);
        JS_FreeValue(ctx, out);
        return r;
    }

    /* 类值反射面（静态字段/方法/访问器 + 固有 length/name/prototype）。
     * 类值不能进 qz_tojs（低 32 位是 clsId），必须在通用内建分派前分流。 */
    {
        int32_t cls0 = qz_clsvalue_of(a0);
        int32_t ncls = n >= 0 ? n : 0;
        if (!strcmp(nm, "Object.assign")) {
            if (cls0 >= 0) {
                int64_t rawArgs[4] = { a0, a1, a2, a3 };
                for (int ai = 1; ai < ncls && ai < 4; ai++) {
                    int32_t sc = qz_clsvalue_of(rawArgs[ai]);
                    if (sc >= 0) { qz_class_assign_into(ctx, a0, sc); continue; }
                    JSValue sv = qz_tojs(ctx, rawArgs[ai]);
                    if (JS_IsNull(sv) || JS_IsUndefined(sv) || !JS_IsObject(sv)) { JS_FreeValue(ctx, sv); continue; }
                    JSPropertyEnum *tab = NULL; uint32_t pn = 0;
                    if (JS_GetOwnPropertyNames(ctx, &tab, &pn, sv,
                            JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_ENUM_ONLY) == 0) {
                        for (uint32_t pi = 0; pi < pn; pi++) {
                            JSValue kv = JS_AtomToValue(ctx, tab[pi].atom);
                            int32_t sid = qz_class_key_sid(ctx, cls0, kv);
                            if (sid != -1) {
                                JSValue pv = JS_GetProperty(ctx, sv, tab[pi].atom);
                                qz_class_set_static_impl(ctx, cls0, sid, qz_ret(ctx, pv), 1);
                                JS_FreeValue(ctx, pv);
                            }
                            JS_FreeValue(ctx, kv);
                            JS_FreeAtom(ctx, tab[pi].atom);
                        }
                        js_free(ctx, tab);
                    }
                    JS_FreeValue(ctx, sv);
                }
                return a0;
            }
            if (ncls <= 4) {
                int64_t rawArgs[4] = { a0, a1, a2, a3 };
                int anyCls = 0;
                for (int ai = 1; ai < ncls; ai++) if (qz_clsvalue_of(rawArgs[ai]) >= 0) anyCls = 1;
                if (anyCls) {
                    for (int ai = 1; ai < ncls; ai++) {
                        int32_t sc = qz_clsvalue_of(rawArgs[ai]);
                        if (sc >= 0) { qz_class_assign_into(ctx, a0, sc); continue; }
                        JSValue srcv = qz_tojs(ctx, rawArgs[ai]);
                        if (JS_IsNull(srcv) || JS_IsUndefined(srcv) || !JS_IsObject(srcv)) { JS_FreeValue(ctx, srcv); continue; }
                        uint32_t aoff = 0;
                        int dMem = qz_mem_block_of(a0, &aoff);
                        JSValue dstv = dMem ? JS_UNDEFINED : qz_tojs(ctx, a0);
                        JSPropertyEnum *tab = NULL; uint32_t pn = 0;
                        if (JS_GetOwnPropertyNames(ctx, &tab, &pn, srcv,
                                JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_ENUM_ONLY) == 0) {
                            for (uint32_t pi = 0; pi < pn; pi++) {
                                JSValue pv = JS_GetProperty(ctx, srcv, tab[pi].atom);
                                if (dMem) qz_mem_assign_atom(ctx, a0, aoff, tab[pi].atom, pv);
                                else if (JS_IsObject(dstv)) JS_SetProperty(ctx, dstv, tab[pi].atom, JS_DupValue(ctx, pv));
                                JS_FreeValue(ctx, pv);
                                JS_FreeAtom(ctx, tab[pi].atom);
                            }
                            js_free(ctx, tab);
                        }
                        JS_FreeValue(ctx, srcv);
                        JS_FreeValue(ctx, dstv);
                    }
                    return a0;
                }
            }
        }
        if (cls0 >= 0) {
            if (!strcmp(nm, "Reflect.construct")) {
                int32_t na = qz_arr_len(a1);
                int64_t av[4] = { QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE, QZ_UNDEF_HANDLE };
                for (int32_t i = 0; i < na && i < 4; i++) av[i] = qz_arr_at(a1, i);
                return qz_guest_new_dynamic(a0, av[0], av[1], av[2], av[3]);
            }
            if (!strcmp(nm, "Object.getPrototypeOf") || !strcmp(nm, "Reflect.getPrototypeOf")) {
                int32_t par = -1, bpid = -1;
                uint32_t off = qz_clsmeta_item_off(cls0);
                if (off) {
                    memcpy(&par, (const unsigned char *)(uintptr_t)off + 4, 4);
                    memcpy(&bpid, (const unsigned char *)(uintptr_t)off + 36, 4);
                }
                if (par >= 0 && par != cls0) return qz_guest_class_value(par);
                JSValue v = JS_UNDEFINED;
                if (off && bpid >= 0) {
                    size_t bl = 0;
                    const char *bn = qz_str_by_id(bpid, &bl);
                    if (bn && bl > 0 && bl < 120) {
                        char bname[128];
                        memcpy(bname, bn, bl); bname[bl] = '\0';
                        v = qz_global_path(ctx, bname);
                    }
                } else {
                    v = qz_global_path(ctx, "Function.prototype");
                }
                int64_t r = qz_ret(ctx, v);
                JS_FreeValue(ctx, v);
                return r;
            }
            if (!strcmp(nm, "Object.freeze")) { qz_class_freeze_seal(cls0, 1); return a0; }
            if (!strcmp(nm, "Object.seal")) { qz_class_freeze_seal(cls0, 0); return a0; }
            if (!strcmp(nm, "Object.preventExtensions")) { qz_clsflag_set(cls0, 2, 1); return a0; }
            if (!strcmp(nm, "Reflect.preventExtensions")) {
                qz_clsflag_set(cls0, 2, 1);
                return (int64_t)(((uint64_t)0x7FFC << 48) | 1u);
            }
            if (!strcmp(nm, "Object.isFrozen"))
                return (int64_t)(((uint64_t)0x7FFC << 48) | (uint32_t)(qz_class_is_frozen_derived(cls0) ? 1u : 0u));
            if (!strcmp(nm, "Object.isSealed"))
                return (int64_t)(((uint64_t)0x7FFC << 48) | (uint32_t)(qz_class_is_sealed_derived(cls0) ? 1u : 0u));
            if (!strcmp(nm, "Object.isExtensible") || !strcmp(nm, "Reflect.isExtensible")) {
                int ex = !(qz_clsflag_get(cls0, 0) || qz_clsflag_get(cls0, 1) || qz_clsflag_get(cls0, 2));
                return (int64_t)(((uint64_t)0x7FFC << 48) | (uint32_t)(ex ? 1u : 0u));
            }
            if (!strcmp(nm, "Object.getOwnPropertyNames")) {
                JSValue arr = qz_class_own_keys_array(ctx, cls0, 0, 1, 0);
                int64_t r = qz_ret(ctx, arr); JS_FreeValue(ctx, arr); return r;
            }
            if (!strcmp(nm, "Object.keys")) {
                JSValue arr = qz_class_own_keys_array(ctx, cls0, 1, 1, 0);
                int64_t r = qz_ret(ctx, arr); JS_FreeValue(ctx, arr); return r;
            }
            if (!strcmp(nm, "Object.values")) {
                JSValue arr = qz_class_own_values_array(ctx, cls0, 0);
                int64_t r = qz_ret(ctx, arr); JS_FreeValue(ctx, arr); return r;
            }
            if (!strcmp(nm, "Object.entries")) {
                JSValue arr = qz_class_own_values_array(ctx, cls0, 1);
                int64_t r = qz_ret(ctx, arr); JS_FreeValue(ctx, arr); return r;
            }
            if (!strcmp(nm, "Object.getOwnPropertySymbols")) {
                JSValue arr = qz_class_own_keys_array(ctx, cls0, 0, 0, 1);
                int64_t r = qz_ret(ctx, arr); JS_FreeValue(ctx, arr); return r;
            }
            if (!strcmp(nm, "Reflect.ownKeys")) {
                JSValue arr = qz_class_own_keys_array(ctx, cls0, 0, 1, 1);
                int64_t r = qz_ret(ctx, arr); JS_FreeValue(ctx, arr); return r;
            }
            if (!strcmp(nm, "Object.getOwnPropertyDescriptor") || !strcmp(nm, "Reflect.getOwnPropertyDescriptor")) {
                JSValue key = qz_tojs(ctx, a1);
                int found = 0;
                JSValue d = qz_class_desc_for_key(ctx, cls0, key, &found);
                JS_FreeValue(ctx, key);
                if (!found) { JS_FreeValue(ctx, d); return QZ_UNDEF_HANDLE; }
                int64_t r = qz_ret(ctx, d); JS_FreeValue(ctx, d); return r;
            }
            if (!strcmp(nm, "Object.getOwnPropertyDescriptors")) {
                JSValue out = qz_class_gopds_obj(ctx, cls0);
                int64_t r = qz_ret(ctx, out); JS_FreeValue(ctx, out); return r;
            }
            if (!strcmp(nm, "Object.hasOwn")) {
                JSValue key = qz_tojs(ctx, a1);
                int found = 0;
                JSValue d = qz_class_desc_for_key(ctx, cls0, key, &found);
                JS_FreeValue(ctx, d); JS_FreeValue(ctx, key);
                return (int64_t)(((uint64_t)0x7FFC << 48) | (uint32_t)(found ? 1u : 0u));
            }
            if (!strcmp(nm, "Reflect.has")) {
                JSValue key = qz_tojs(ctx, a1);
                int hit = qz_class_has_prop(ctx, cls0, key);
                JS_FreeValue(ctx, key);
                return (int64_t)(((uint64_t)0x7FFC << 48) | (uint32_t)(hit ? 1u : 0u));
            }
            if (!strcmp(nm, "Reflect.get")) {
                JSValue key = qz_tojs(ctx, a1);
                int32_t sid = qz_class_key_sid(ctx, cls0, key);
                int found = 0;
                int64_t recv = n >= 3 ? a2 : a0;
                int64_t rv = sid != -1 ? qz_class_get_prop(ctx, cls0, sid, recv, &found) : QZ_UNDEF_HANDLE;
                JS_FreeValue(ctx, key);
                return found ? rv : QZ_UNDEF_HANDLE;
            }
            if (!strcmp(nm, "Reflect.set")) {
                JSValue key = qz_tojs(ctx, a1);
                int32_t sid = qz_class_key_sid(ctx, cls0, key);
                int ok = sid != -1 ? qz_class_set_static_impl(ctx, cls0, sid, a2, 0) : 0;
                JS_FreeValue(ctx, key);
                return (int64_t)(((uint64_t)0x7FFC << 48) | (uint32_t)(ok ? 1u : 0u));
            }
            if (!strcmp(nm, "Reflect.deleteProperty")) {
                JSValue key = qz_tojs(ctx, a1);
                int32_t sid = qz_class_key_sid(ctx, cls0, key);
                int ok = sid != -1 ? qz_class_delete_static_impl(ctx, cls0, sid, 0) : 1;
                JS_FreeValue(ctx, key);
                return (int64_t)(((uint64_t)0x7FFC << 48) | (uint32_t)(ok ? 1u : 0u));
            }
            if (!strcmp(nm, "Object.defineProperty") || !strcmp(nm, "Reflect.defineProperty")) {
                int is_reflect = !strcmp(nm, "Reflect.defineProperty");
                JSValue key = qz_tojs(ctx, a1);
                JSValue desc = qz_tojs(ctx, a2);
                int rc = qz_class_define_raw(ctx, cls0, key, desc);
                JS_FreeValue(ctx, key);
                JS_FreeValue(ctx, desc);
                if (rc == 0) return is_reflect ? (int64_t)(((uint64_t)0x7FFC << 48) | 1u) : a0;
                if (rc == 1 && is_reflect) return (int64_t)((uint64_t)0x7FFC << 48);
                qz_set_throw(ctx, JS_NewTypeError(ctx, "Object.defineProperty failed"));
                return ((int64_t)0x7FF9 << 48);
            }
            if (!strcmp(nm, "Object.defineProperties")) {
                JSValue props = qz_tojs(ctx, a1);
                if (!JS_IsObject(props)) {
                    JS_FreeValue(ctx, props);
                    qz_set_throw(ctx, JS_NewTypeError(ctx, "Cannot convert undefined or null to object"));
                    return ((int64_t)0x7FF9 << 48);
                }
                int rc = qz_class_define_props(ctx, cls0, props);
                JS_FreeValue(ctx, props);
                if (rc == 0) return a0;
                qz_set_throw(ctx, JS_NewTypeError(ctx, "Object.defineProperties failed"));
                return ((int64_t)0x7FF9 << 48);
            }
        }
    }

    /* in-module POJO 的 freeze/seal/preventExtensions：标志必须落回内存块，
     * 否则 emit 的 prot_check 看不到（qz_tojs 只造临时对象）。返回原句柄。*/
    {
        uint32_t foff = 0;
        if (qz_mem_block_of(a0, &foff)) {
            int f = 0;
            if (!strcmp(nm, "Object.freeze")) f = QZ_POJO_FROZEN | QZ_POJO_SEALED | QZ_POJO_NONEXT;
            else if (!strcmp(nm, "Object.seal")) f = QZ_POJO_SEALED | QZ_POJO_NONEXT;
            else if (!strcmp(nm, "Object.preventExtensions")) f = QZ_POJO_NONEXT;
            if (f) { qz_pojo_set_flags(foff, f); return a0; }
            if (!strcmp(nm, "Reflect.preventExtensions")) {
                qz_pojo_set_flags(foff, QZ_POJO_NONEXT);
                return (int64_t)(((uint64_t)0x7FFC << 48) | 1u);
            }
            if (!strcmp(nm, "Reflect.isExtensible")) {
                int fl = qz_pojo_flags(foff);
                int ex = !(fl & (QZ_POJO_FROZEN | QZ_POJO_SEALED | QZ_POJO_NONEXT));
                return (int64_t)(((uint64_t)0x7FFC << 48) | (uint32_t)ex);
            }
        }
    }
    if (!strcmp(nm, "Reflect.set")) {
        uint32_t roff = 0;
        if (qz_mem_block_of(a0, &roff)) {
            JSValue key = qz_tojs(ctx, a1);
            int ok = qz_reflect_set_mem(ctx, a0, roff, key, a2, n >= 4, a3);
            JS_FreeValue(ctx, key);
            return (int64_t)(((uint64_t)0x7FFC << 48) | (uint32_t)(ok ? 1 : 0));
        } else if (((uint64_t)a0 >> 48) == 0x7FFB) {
            if (n < 4) {
                qz_guest_set_index(a0, a1, a2);
                return (int64_t)(((uint64_t)0x7FFC << 48) | 1u);
            }
        } else {
            JSValue key = qz_tojs(ctx, a1);
            if (!JS_IsSymbol(key)) {
                size_t kn = 0;
                const char *ks = JS_ToCStringLen(ctx, &kn, key);
                int32_t ai = ks ? qz_acc_find_bytes(a0, ks, kn) : -1;
                if (ai >= 0) {
                    int64_t sclo = g_accs[ai].setClo;
                    int64_t rh = n >= 4 ? a3 : a0;
                    if (ks) JS_FreeCString(ctx, ks);
                    JS_FreeValue(ctx, key);
                    if (sclo) {
                        qz_guest_closure_call(sclo, a2, 0, 0, 0, QZ_UNDEF_HANDLE, rh);
                        return (int64_t)(((uint64_t)0x7FFC << 48) | 1u);
                    }
                    return (int64_t)((uint64_t)0x7FFC << 48);
                }
                if (ks) JS_FreeCString(ctx, ks);
            }
            JS_FreeValue(ctx, key);
        }
    }
    if (!strcmp(nm, "Reflect.deleteProperty")) {
        uint32_t roff = 0;
        if (qz_mem_block_of(a0, &roff)) {
            JSValue key = qz_tojs(ctx, a1);
            int cf = 1;
            if (JS_IsSymbol(key)) {
                qz_sym_state_t st;
                qz_symprop_state(roff, key, &st);
                if (st.exists && !st.configurable) cf = 0;
            } else {
                size_t kn = 0;
                const char *ks = JS_ToCStringLen(ctx, &kn, key);
                if (ks) {
                    qz_mem_state_t st;
                    if (qz_mem_state(ctx, a0, roff, ks, kn, &st) && !st.configurable) cf = 0;
                    JS_FreeCString(ctx, ks);
                }
            }
            JS_FreeValue(ctx, key);
            if (!cf) return (int64_t)((uint64_t)0x7FFC << 48);
            return qz_guest_delete_index(a0, a1);
        } else if (((uint64_t)a0 >> 48) == 0x7FFB) {
            return qz_guest_delete_index(a0, a1);
        } else {
            JSValue key = qz_tojs(ctx, a1);
            if (!JS_IsSymbol(key)) {
                size_t kn = 0;
                const char *ks = JS_ToCStringLen(ctx, &kn, key);
                if (ks && qz_acc_find_bytes(a0, ks, kn) >= 0) {
                    qz_acc_delete_named(a0, ks, kn);
                    JS_FreeCString(ctx, ks);
                    JS_FreeValue(ctx, key);
                    return qz_guest_delete_index(a0, a1);
                }
                if (ks) JS_FreeCString(ctx, ks);
            }
            JS_FreeValue(ctx, key);
        }
    }
    if (!strcmp(nm, "Reflect.get")) {
        uint32_t roff = 0;
        if (qz_mem_block_of(a0, &roff)) {
            JSValue key = qz_tojs(ctx, a1);
            int handled = 0;
            int64_t rv = qz_reflect_get_mem(ctx, a0, roff, key, n >= 3, a2, &handled);
            JS_FreeValue(ctx, key);
            if (handled) return rv;
        } else {
            JSValue key = qz_tojs(ctx, a1);
            if (!JS_IsSymbol(key)) {
                size_t kn = 0;
                const char *ks = JS_ToCStringLen(ctx, &kn, key);
                int32_t ai = ks ? qz_acc_find_bytes(a0, ks, kn) : -1;
                if (ai >= 0) {
                    int64_t gclo = g_accs[ai].getClo;
                    int64_t rh = n >= 3 ? a2 : a0;
                    if (ks) JS_FreeCString(ctx, ks);
                    JS_FreeValue(ctx, key);
                    return gclo ? qz_guest_closure_call(gclo, 0, 0, 0, 0, QZ_UNDEF_HANDLE, rh) : QZ_UNDEF_HANDLE;
                }
                if (ks) JS_FreeCString(ctx, ks);
            }
            JS_FreeValue(ctx, key);
        }
    }
    if (!strcmp(nm, "Reflect.has")) {
        uint32_t roff = 0;
        if (qz_mem_block_of(a0, &roff)) {
            JSValue key = qz_tojs(ctx, a1);
            int has = qz_reflect_has_mem(ctx, a0, roff, key);
            JS_FreeValue(ctx, key);
            return (int64_t)(((uint64_t)0x7FFC << 48) | (uint32_t)(has ? 1 : 0));
        }
    }
    if (!strcmp(nm, "Object.defineProperty") || !strcmp(nm, "Reflect.defineProperty")) {
        int is_reflect = !strcmp(nm, "Reflect.defineProperty");
        JSValue kd = qz_tojs(ctx, a1), dd = qz_tojs(ctx, a2);
        int dr = qz_mem_define_acc_js(ctx, a0, kd, dd);
        if (dr < 0) dr = qz_mem_define_data_js(ctx, a0, kd, dd);
        (void)dr;
        JS_FreeValue(ctx, kd); JS_FreeValue(ctx, dd);
        if (dr == 0) return is_reflect ? (int64_t)(((uint64_t)0x7FFC << 48) | 1u) : a0;
        if (dr == 1 && is_reflect) return (int64_t)((uint64_t)0x7FFC << 48);
        if (dr > 0) { qz_set_throw(ctx, JS_NewTypeError(ctx, "Object.defineProperty failed")); return ((int64_t)0x7FF9 << 48); }
    }
    if (!strcmp(nm, "Object.defineProperties")) {
        uint32_t doff = 0;
        if (qz_mem_block_of(a0, &doff)) {
            JSValue props = qz_tojs(ctx, a1);
            int all_ok = 1, any_done = 0, is_obj = 0;
            if (JS_IsObject(props)) {
                is_obj = 1;
                JSPropertyEnum *ptab = NULL; uint32_t pn = 0;
                if (JS_GetOwnPropertyNames(ctx, &ptab, &pn, props, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_ENUM_ONLY) == 0) {
                    for (uint32_t i = 0; i < pn; i++) {
                        JSValue pv = JS_GetProperty(ctx, props, ptab[i].atom);
                        int ok = qz_desc_syntax_ok(ctx, pv);
                        JS_FreeValue(ctx, pv);
                        if (!ok) { all_ok = 0; break; }
                    }
                    if (all_ok) for (uint32_t i = 0; i < pn; i++) {
                        JSValue pv = JS_GetProperty(ctx, props, ptab[i].atom);
                        JSValue kk = JS_AtomToValue(ctx, ptab[i].atom);
                        int dr = qz_mem_define_acc_js(ctx, a0, kk, pv);
                        if (dr < 0) dr = qz_mem_define_data_js(ctx, a0, kk, pv);
                        JS_FreeValue(ctx, kk); JS_FreeValue(ctx, pv);
                        if (dr != 0) { all_ok = 0; break; }
                        (void)any_done;
                    }
                    for (uint32_t i = 0; i < pn; i++) JS_FreeAtom(ctx, ptab[i].atom);
                    js_free(ctx, ptab);
                }
            }
            JS_FreeValue(ctx, props);
            if (!all_ok) { qz_set_throw(ctx, JS_NewTypeError(ctx, "Object.defineProperties failed")); return ((int64_t)0x7FF9 << 48); }
            if (is_obj) return a0;
        }
    }
    if (!strcmp(nm, "Object.assign") && a0 != (int64_t)0x7FF9000000000000ULL) {
        uint32_t aoff = 0;
        if (qz_mem_block_of(a0, &aoff)) {
            JSValue argv[16];
            int argc = qz_collect_args(ctx, argv, 16,
                                       qz_tojs(ctx, a0), qz_tojs(ctx, a1),
                                       qz_tojs(ctx, a2), qz_tojs(ctx, a3),
                                       qz_tojs(ctx, ovf), n >= 0 ? n : -1);
            for (int ai = 1; ai < argc; ai++) {
                JSValue src = argv[ai];
                int boxed = 0;
                if (JS_IsNull(src) || JS_IsUndefined(src)) continue;
                if (!JS_IsObject(src)) {
                    src = JS_ToObject(ctx, src);
                    if (JS_IsException(src)) { JS_FreeValue(ctx, JS_GetException(ctx)); continue; }
                    boxed = 1;
                }
                JSPropertyEnum *tab = NULL; uint32_t pn = 0;
                if (JS_GetOwnPropertyNames(ctx, &tab, &pn, src,
                        JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_ENUM_ONLY) == 0) {
                    for (uint32_t i = 0; i < pn; i++) {
                        JSValue v = JS_GetProperty(ctx, src, tab[i].atom);
                        qz_mem_assign_atom(ctx, a0, aoff, tab[i].atom, v);
                        JS_FreeValue(ctx, v);
                        JS_FreeAtom(ctx, tab[i].atom);
                    }
                    js_free(ctx, tab);
                }
                if (boxed) JS_FreeValue(ctx, src);
            }
            for (int i = 0; i < argc; i++) JS_FreeValue(ctx, argv[i]);
            return a0;
        }
    }
    /* Object.* 反射原语（keys/values/entries/getPrototypeOf/freeze/assign/…）要把
     * 接收者/源物化成普通 JS 对象；类值物化 = 拿 clsId 当内存基址读垃圾 → loud。
     * 静态方法/访问器/字段的读写不经这里（prop_get/prop_set/method_call 按 clsId 查表）。*/
    if (!strncmp(nm, "Object.", 7)) {
        int64_t argv[4] = { a0, a1, a2, a3 };
        for (int i = 0; i < 4; i++)
            if (qz_clsvalue_of(argv[i]) >= 0) { qz_clsval_loud(ctx, nm); return 0; }
    }
    JSValue fn = qz_builtin_lookup(ctx, nm);
    if (JS_IsException(fn)) { JS_FreeValue(ctx, fn); return 0; }
    /* 非函数（常量 / 原型对象）：直接作为调用结果 */
    if (!JS_IsFunction(ctx, fn)) {
        int64_t out = qz_builtin_val_handle(ctx, fn);   /* 对象 → 0x7FFD（宿主承载），原始值 → 原 tag */
        return out;
    }

    /* Map/Set/WeakMap/WeakSet/Proxy 规范无 [[Call]] → 普通调用必须 TypeError。
     * new 形态已改由发射端走 qz.builtin_fn + qz.new_dynamic，不经此分支，
     * 故此名字到此即普通调用，一律 loud（不按实参形状猜形态，两档同规则）。 */
    if (qz_is_require_new_name(nm)) {
        /* 抛真 TypeError 对象（有 name/message/原型链），不是裸字符串：catch (e) →
         * e.message / e instanceof TypeError 两档必须同形；文案对齐 oracle（V8）。 */
        qz_set_throw(ctx, JS_NewTypeError(ctx, "Constructor %s requires 'new'", nm));
        JS_FreeValue(ctx, fn);
        return ((int64_t)0x7FF9 << 48);
    }

    JSValue argv[16];
    /* n = 调用点已知的实参个数：显式 undefined 也是实参（String(undefined) 必须是
     * "undefined"，不能收成 String() = ""）。n<0（展开实参）沿用旧推断。 */
    int argc = qz_collect_args(ctx, argv, 16,
                               qz_tojs(ctx, a0), qz_tojs(ctx, a1),
                               qz_tojs(ctx, a2), qz_tojs(ctx, a3),
                               qz_tojs(ctx, ovf), n >= 0 ? n : -1);
    int arity = qz_arity_of(nm);
    if (arity >= 0 && arity < argc) argc = arity;
    if (n >= 0 && n < argc) argc = n;

    /* 普通调用按各自 [[Call]] 语义（与规范一致）：Date(x) 产字符串而非 Date 对象；
     * Error/RegExp/Array/TypedArray 的 [[Call]] 本就等价于 construct。
     * new 形态的发射走 qz.new_builtin（construct 语义 + 实参数 n），不经此分支；
     * 无 [[Call]] 的名字（Map/Set/WeakMap/WeakSet/Proxy）已在上面抛 TypeError。 */
    /* 点号成员（Promise.resolve / Number.isInteger…）的 this 是父对象：
     * 静态方法按规范检查 this，传 undefined 会 TypeError。 */
    JSValue self = JS_UNDEFINED;
    const char *dot = strrchr(nm, '.');
    if (dot) {
        char parent[128];
        size_t plen = (size_t)(dot - nm);
        memcpy(parent, nm, plen); parent[plen] = '\0';
        self = qz_global_path(ctx, parent);
    }
    JSValue res = JS_Call(ctx, fn, self, argc, argv);
    for (int i = 0; i < argc; i++) JS_FreeValue(ctx, argv[i]);
    JS_FreeValue(ctx, self);
    JS_FreeValue(ctx, fn);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, res);
        /* 宿主档：throwValue(e) 设 __err + 返回 undefined（loud、可 catch）。 */
        JSValue ex = JS_GetException(ctx);
        if (!JS_IsException(ex)) qz_set_throw(ctx, ex);
        else JS_FreeValue(ctx, ex);
        return ((int64_t)0x7FF9 << 48);
    }
    int64_t out = qz_ret(ctx, res);
    JS_FreeValue(ctx, res);
    return out;
}

/* x instanceof 内建类：ES OrdinaryHasInstance。
 * Symbol.hasInstance 是 **symbol 值**（不可调）——旧实现把它当函数 JS_Call →
 * 永远 0（静默错判）；且 quickjs-ng 公开头无 JS_ATOM_Symbol_hasInstance /
 * JS_GetPrototypeOfVal，故：symbol 值经 JS_ValueToAtom 转内部 atom 查
 * ctor[Symbol.hasInstance]，原型链回退用 Object.getPrototypeOf（公开导出）。*/
static int32_t qz_instanceof_helper(JSContext *ctx, JSValue ctor, JSValue val)
{
    JSValue glob = JS_GetGlobalObject(ctx);
    JSValue symObj = JS_GetPropertyStr(ctx, glob, "Symbol");
    JS_FreeValue(ctx, glob);
    if (JS_IsException(symObj) || !JS_IsObject(symObj)) { JS_FreeValue(ctx, symObj); return -1; }
    JSValue hiSym = JS_GetPropertyStr(ctx, symObj, "hasInstance");
    JS_FreeValue(ctx, symObj);
    if (JS_IsException(hiSym) || !JS_IsSymbol(hiSym)) { JS_FreeValue(ctx, hiSym); return -1; }
    JSAtom hi = JS_ValueToAtom(ctx, hiSym);
    JS_FreeValue(ctx, hiSym);
    JSValue m = JS_GetProperty(ctx, ctor, hi);
    JS_FreeAtom(ctx, hi);
    if (JS_IsException(m)) { JS_FreeValue(ctx, JS_GetException(ctx)); return -1; }
    if (JS_IsFunction(ctx, m)) {
        JSValue r = JS_Call(ctx, m, ctor, 1, &val);
        JS_FreeValue(ctx, m);
        if (JS_IsException(r)) { JS_FreeValue(ctx, r); return -1; }
        int b = JS_ToBool(ctx, r);
        JS_FreeValue(ctx, r);
        return b;
    }
    JS_FreeValue(ctx, m);
    JSValue proto = JS_GetPropertyStr(ctx, ctor, "prototype");
    if (JS_IsException(proto) || !JS_IsObject(proto)) { JS_FreeValue(ctx, proto); return 0; }
    glob = JS_GetGlobalObject(ctx);
    JSValue gpo = JS_GetPropertyStr(ctx, glob, "Object");
    JS_FreeValue(ctx, glob);
    gpo = JS_GetPropertyStr(ctx, gpo, "getPrototypeOf");
    if (JS_IsException(gpo) || !JS_IsFunction(ctx, gpo)) { JS_FreeValue(ctx, gpo); JS_FreeValue(ctx, proto); return 0; }
    int32_t found = 0;
    JSValue p = JS_IsObject(val) ? JS_DupValue(ctx, val) : JS_UNDEFINED;
    for (int i = 0; i < 128 && JS_IsObject(p); i++) {
        if (JS_IsSameValue(ctx, p, proto)) { found = 1; break; }
        JSValue next = JS_Call(ctx, gpo, JS_UNDEFINED, 1, &p);
        JS_FreeValue(ctx, p);
        if (JS_IsException(next)) break;
        p = next;
    }
    JS_FreeValue(ctx, p);
    JS_FreeValue(ctx, gpo);
    JS_FreeValue(ctx, proto);
    return found;
}

static const char *qz_clsmeta_err_builtin(int32_t clsId)
{
    static const char *const errs[] = { "Error", "TypeError", "RangeError", "SyntaxError",
                                        "ReferenceError", "EvalError", "URIError" };
    int32_t cur = clsId;
    for (int guard = 0; cur >= 0 && guard < 64; guard++) {
        uint32_t off = qz_clsmeta_item_off(cur);
        if (!off) break;
        int32_t bid = -1, parent = -1;
        memcpy(&bid, (const void *)(uintptr_t)(off + 36), 4);
        memcpy(&parent, (const void *)(uintptr_t)(off + 4), 4);
        if (bid >= 0) {
            size_t bl = 0;
            const char *bp = qz_str_by_id(bid, &bl);
            if (!bp) return NULL;
            for (size_t i = 0; i < sizeof(errs) / sizeof(errs[0]); i++) {
                size_t el = strlen(errs[i]);
                if (bl == el && memcmp(bp, errs[i], bl) == 0) return errs[i];
            }
            return NULL;
        }
        cur = parent;
    }
    return NULL;
}

static int32_t qz_builtin_parent_match(int32_t clsId, const char *name, size_t nlen)
{
    const char *errs[] = { "Error", "TypeError", "RangeError", "SyntaxError", "ReferenceError", "EvalError" };
    int32_t cur = clsId;
    for (int guard = 0; cur >= 0 && guard < 64; guard++) {
        uint32_t off = qz_clsmeta_item_off(cur);
        if (!off) break;
        int32_t bid = -1, parent = -1;
        memcpy(&bid, (const void *)(uintptr_t)(off + 36), 4);
        memcpy(&parent, (const void *)(uintptr_t)(off + 4), 4);
        if (bid >= 0) {
            size_t bl = 0;
            const char *bp = qz_str_by_id(bid, &bl);
            if (!bp) return 0;
            if (bl == nlen && memcmp(bp, name, bl) == 0) return 1;
            if (nlen == 5 && memcmp(name, "Error", 5) == 0) {
                for (size_t i = 0; i < sizeof(errs) / sizeof(errs[0]); i++) {
                    size_t el = strlen(errs[i]);
                    if (bl == el && memcmp(bp, errs[i], bl) == 0) return 1;
                }
            }
            return 0;
        }
        cur = parent;
    }
    return 0;
}

__attribute__((export_name("instanceof_builtin")))
int32_t qz_guest_instanceof_builtin(int64_t x, int32_t id)
{
    if (!g_current_rt) return 0;
    JSContext *ctx = qz_get_active_jsctx(g_current_rt);
    if (!ctx) return 0;
    size_t len = 0;
    const char *name = qz_str_by_id(id, &len);
    if (!name || len >= 128) return 0;
    char nm[128];
    memcpy(nm, name, len); nm[len] = '\0';
    if ((uint16_t)((uint64_t)x >> 48) == 0x7FFE) {
        uint32_t off = (uint32_t)((uint64_t)x & 0xFFFFFFFFu);
        int32_t clsId = -1;
        if (off) memcpy(&clsId, (const void *)(uintptr_t)off, 4);
        if (clsId >= 0 && qz_builtin_parent_match(clsId, nm, len)) return 1;
    }

    JSValue v = qz_builtin_lookup(ctx, nm);
    if (JS_IsException(v) || !JS_IsFunction(ctx, v)) { JS_FreeValue(ctx, v); return 0; }

    JSValue val = qz_tojs(ctx, x);
    int32_t result = qz_instanceof_helper(ctx, v, val);
    if (result < 0) result = 0;   /* helper 不可用（无 Symbol 等）：保持旧回退语义 */
    JS_FreeValue(ctx, val);
    JS_FreeValue(ctx, v);
    return result;
}

/* 实例 instanceof 用户类：实例头 [off:i32] = clsId；沿 classMeta 父链比对，
 * 与 instanceof_dyn 一致。*/
__attribute__((export_name("instanceof_op")))
int64_t qz_guest_instanceof_op(int64_t obj, int32_t clsId)
{
    { int hb = 0; if (qz_instanceof_cls_has_instance(clsId, obj, &hb))
        return (int64_t)(((uint64_t)0x7FFC << 48) | (hb ? 1u : 0u)); }
    uint64_t u = (uint64_t)obj;
    uint16_t utag = (uint16_t)(u >> 48);
    if (utag == 0x7FFD) {   // 宿主承载实例（extends 内建）：__qzClsId → classMeta 父链
        JSContext *ctx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
        if (!ctx) return (int64_t)((uint64_t)0x7FFC << 48);
        JSValue o = qz_tojs(ctx, obj);
        JSValue cidv = JS_GetPropertyStr(ctx, o, "__qzClsId");
        int32_t cid = -1;
        if (JS_IsNumber(cidv)) { int32_t ci = -1; JS_ToInt32(ctx, &ci, cidv); cid = ci; }
        JS_FreeValue(ctx, cidv);
        int32_t cur = cid, guard = 0;
        while (cur >= 0 && guard++ < 64) {
            if (cur == clsId) { JS_FreeValue(ctx, o); return (int64_t)((uint64_t)0x7FFC << 48) | 1; }
            uint32_t moff = qz_clsmeta_item_off(cur);
            if (!moff) break;
            int32_t p; memcpy(&p, (const unsigned char *)(uintptr_t)moff + 4, 4); cur = p;
        }
        int hit = qz_instanceof_proto_chain_has(ctx, o, clsId);
        JS_FreeValue(ctx, o);
        return (int64_t)(((uint64_t)0x7FFC << 48) | (hit ? 1u : 0u));
    }
    if (utag != 0x7FFE && utag != 0x7FFB) {
        JSContext *ctx = g_current_rt ? qz_get_active_jsctx(g_current_rt) : NULL;
        if (!ctx) return (int64_t)((uint64_t)0x7FFC << 48);
        JSValue o = qz_tojs(ctx, obj);
        int hit = qz_instanceof_proto_chain_has(ctx, o, clsId);
        JS_FreeValue(ctx, o);
        return (int64_t)(((uint64_t)0x7FFC << 48) | (hit ? 1u : 0u));
    }
    if (utag != 0x7FFE) return (int64_t)((uint64_t)0x7FFC << 48) | 0;
    int32_t cid = *(int32_t *)(uintptr_t)(uint32_t)(u & 0xFFFFFFFFu);
    int32_t cur = cid, guard = 0;
    while (cur >= 0 && guard++ < 64) {
        if (cur == clsId) return (int64_t)((uint64_t)0x7FFC << 48) | 1;
        uint32_t moff = qz_clsmeta_item_off(cur);
        if (!moff) break;
        int32_t p; memcpy(&p, (const unsigned char *)(uintptr_t)moff + 4, 4);
        cur = p;
    }
    return (int64_t)((uint64_t)0x7FFC << 48);
}

/* tagged → 真假。数值：非 0 且非 NaN。字符串：非空。其余句柄：真。
 * 与 emitter 的 truthy 语义一致（false/0/""/null/undefined 为假）。*/
static int qz_tagged_truthy(int64_t v)
{
    uint64_t u = (uint64_t)v;
    uint16_t t = (uint16_t)(u >> 48);
    if (t == 0x7FF9) return (uint32_t)u > 1;          /* null(1)/undefined(0) → 假 */
    if (t == 0x7FFC) return (int)(u & 1u);            /* 布尔 */
    if (t == 0x7FFA) {                                /* 字符串：长度前缀 */
        uint32_t off = (uint32_t)(u & 0xFFFFFFFFu);
        int32_t len = 0; memcpy(&len, (const void *)(uintptr_t)off, 4);
        return len > 0;
    }
    if (t >= 0x7FFB && t <= 0x7FFF) return 1;         /* 数组/闭包/实例/宿主对象 → 真 */
    double d; memcpy(&d, &v, 8);
    return (d == d) && (d != 0.0);
}
