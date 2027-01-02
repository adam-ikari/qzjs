/*
 * qzjs C Bridge Layer (execution model A)
 *
 * Creates the internal 'pal' JS object whose primitives map directly onto the
 * qzjs thread's libuv loop and the host message boundary. All libuv callbacks
 * run on the qzjs thread, so JS_Call happens directly — the PAL-era deferred
 * callback queue is gone.
 *
 *   timeNow / hrtime / log / randomBytes — sync, inlined to uv_now / uv_hrtime
 *       / stderr / /dev/urandom (no PAL backend in this model).
 *   timerStart / timerStop — malloc'd uv_timer_t on rt->loop; the uv timer
 *       callback resolves the polyfill's one-shot promise (polyfill only ever
 *       passes repeat=0; setInterval re-schedules setTimeout per tick).
 *   http / fs / storage — direct uv_io_* calls. Each builds a promise
 *       capability, calls the uv_io entry (whose done callback JS_Calls
 *       resolve/reject on the qzjs thread), and hands ownership of the
 *       resolving funcs to a qz_cb_data_t. The streaming HTTP path
 *       (uv_io_http_request_stream) JS_Calls on_headers/on_data/on_end.
 *   postMessage — host boundary: JSON out (qz_post_to_host → mailbox /
 *       main-RT uplink); __qz_dispatch__ handles inbound host JSON (source 0).
 */

/* realpath() / dirname() are XSI, not plain POSIX: in builds with
 * -D_POSIX_C_SOURCE=200809L (the test/ targets use it for a uniform feature set)
 * stdlib.h/libgen.h do not declare them, and the implicit declaration fails to
 * compile under -Werror=implicit-function-declaration. So define _XOPEN_SOURCE 700
 * (XSI + POSIX.1-2008 superset) here; it must come before any header. */
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#include "base/qz_rt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <sys/stat.h>
#include <sys/time.h>  /* utimes: struct timeval */
#include <math.h>      /* floor -- fractional utimes seconds */
#include <errno.h>
#include <unistd.h>   /* pread/pwrite/ftruncate/fsync/close -- SyncAccessHandle internals */
#include <fcntl.h>    /* open() */
#include <dirent.h>   /* opendir/readdir/closedir -- synchronous readdir primitive */
#include <sys/sysinfo.h>  /* os.totalmem/freemem/uptime */
#include <sys/vfs.h>      /* statfs -- fs.statfsSync */
#include <sys/resource.h> /* getrusage -- process.cpuUsage */
#include <signal.h>       /* process.kill */
#include <sys/wait.h>     /* WEXITSTATUS -- execSync */
#include <sys/utsname.h>  /* os.machine */
#include <libgen.h>   /* dirname() -- strict mode resolving the parent of a nonexistent path */
#include <limits.h>   /* PATH_MAX -- strict mode realpath buffer */
/* ipc_envelope.h is pure C99 (no uv dependency), so mock builds need it too --
 * the THREAD path's msgq flags and kind constants share one source
 * (bridge_kind_arg / QZ_MSG_FLAG_PORT_TRANSFER). */
#include "ipc/ipc_envelope.h"
#ifndef QZ_USE_MOCK_LIBUV
#include "ipc/ipc_process.h"
#endif

/* ================================================================
 * Forward declarations
 * ================================================================ */

static JSValue js_pal_time_now(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_hrtime(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_log(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_native_eval_script(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_timer_stop(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_timer_start(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_http_request(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_http_request_stream(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_http_request_abort(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_read(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_read_binary(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_write(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_mkdir(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_stat(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_rmdir(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_open_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_pread_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_pwrite_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_ftruncate_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_fsync_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_size_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_close_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_stat_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_exists_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_mkdir_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_readdir_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_remove_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_rmdir_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_rename_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_realpath_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_chmod_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_utimes_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_readlink_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_symlink_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_link_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_fchmod_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_chown_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_lchown_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_fchown_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_getuid(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_cpu_count(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_hardware_concurrency(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_totalmem(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_freemem(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_uptime(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_machine(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_version(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_loadavg(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_getgid(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_getppid(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_memory_usage(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_cpu_usage(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_resource_usage(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_exec_path(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_kill(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_statfs_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_exec_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_futimes_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_lutimes_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_access_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_fstat_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_read_fd_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_write_fd_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static int bridge_mkdir_p(const char *dir);
static JSValue bridge_throw_fs(JSContext *ctx, int err, const char *syscall, const char *path);
static JSValue js_pal_fs_exists(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_remove(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_list(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_storage_get(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_storage_set(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_storage_del(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_random_bytes(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_cwd(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_pid(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_write_stdout(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_write_stderr(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_post_message(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_read_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_fs_write_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_local_storage_path(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_port_create(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_spawn_worker(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_worker_post(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_worker_terminate(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_worker_emit(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_worker_close(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_context_spawn(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_context_suspend(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_context_resume(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
#ifndef QZ_USE_MOCK_LIBUV
static JSValue js_pal_process_spawn(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_process_post(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_process_on_message(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_process_terminate(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_process_ping(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
#endif
static JSValue js_pal_worker_backend(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_pal_context_destroy(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);

/* TCP socket PAL (for JS-level protocol implementations) */
void qz_tcp_io_init(JSContext *ctx, JSValue pal);

/* ================================================================
 * Helper: get qz_t from JSContext / JSRuntime.
 * qz_get_rt_from_ctx is also used by extensions (declared in base/qz_rt.h).
 * ================================================================ */

static qz_ctx_t *get_ctx_from_jsctx(qz_t *rt, JSContext *jsctx)
{
    if (!rt || !jsctx) {
        return NULL;
    }
    for (int i = 0; i < QZ_MAX_CONTEXTS; i++) {
        if (rt->contexts[i] && rt->contexts[i]->jsctx == jsctx) {
            return rt->contexts[i];
        }
    }
    return NULL;
}

/* ================================================================
 * Helper: allocate and init callback data
 * ================================================================ */

static qz_cb_data_t *alloc_cb_data(qz_ctx_t *cctx, JSValue resolve, JSValue reject, qz_t *rt)
{
    qz_cb_data_t *cbd = (qz_cb_data_t *)js_malloc(cctx->jsctx, sizeof(qz_cb_data_t));
    if (!cbd) {
        return NULL;
    }
    cbd->ctx = cctx;
    cbd->resolve = resolve;  /* takes ownership */
    cbd->reject = reject;    /* takes ownership */
    cbd->rt = rt;
    cbd->repeat = 0;
    cbd->handle_idx = -1;
    return cbd;
}

/* Call fn(this_val, argv) and discard the return value; if JS_Call throws, take
 * out and free the pending exception with JS_GetException (otherwise the exception
 * object hangs in the exception slot, polluting later calls / leaking). Used for
 * resolve/reject callbacks, streaming on_headers/on_data/on_end, message dispatch
 * and other async callbacks whose return value is not checked after the call.
 * args are the caller's to free. */
static void qz_js_call_cleanup(JSContext *ctx, JSValueConst fn,
                                 JSValueConst this_val, int argc,
                                 JSValueConst *argv)
{
    JSValue ret = JS_Call(ctx, fn, this_val, argc, argv);
    if (JS_IsException(ret))
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, ret);
}

/* ================================================================
 * Free callback data — shared with context.c for cleanup
 * ================================================================ */

void qz_free_cb_data(JSContext *ctx, void *cbd_)
{
    if (!cbd_) {
        return;
    }
    qz_cb_data_t *cbd = (qz_cb_data_t *)cbd_;
    JS_FreeValue(ctx, cbd->resolve);
    JS_FreeValue(ctx, cbd->reject);
    js_free(ctx, cbd);
}

/* ================================================================
 * Timer machinery — malloc'd uv_timer_t on rt->loop
 *
 * t->data = cbd (qz_cb_data_t holding resolve/reject). The uv close
 * callback frees the timer struct, so the memory stays valid until libuv
 * finishes closing (close callbacks run on the qzjs thread).
 * ================================================================ */

static void qz_timer_close_cb(uv_handle_t *h)
{
    free(h);
}

static void qz_timer_cb(uv_timer_t *t)
{
    qz_cb_data_t *cbd = (qz_cb_data_t *)t->data;
    JSContext *jsctx = cbd->ctx->jsctx;

    JSValue arg = JS_UNDEFINED;
    qz_js_call_cleanup(jsctx, cbd->resolve, JS_UNDEFINED, 1, &arg);

    if (cbd->repeat) {
        /* repeating: stays armed via the uv repeat interval; resolve is a
         * settled-promise no-op on subsequent fires. */
        return;
    }

    /* one-shot: settle and release the slot + cbd + handle struct */
    qz_ctx_t *cctx = cbd->ctx;
    if (cbd->handle_idx >= 0 && cbd->handle_idx < QZ_MAX_HANDLES) {
        if (!JS_IsUndefined(cctx->timer_resolves[cbd->handle_idx])) {
            JS_FreeValue(jsctx, cctx->timer_resolves[cbd->handle_idx]);
            cctx->timer_resolves[cbd->handle_idx] = JS_UNDEFINED;
        }
        cctx->handles[cbd->handle_idx] = NULL;
        cctx->timer_cbds[cbd->handle_idx] = NULL;   /* cbd freed below */
    }
    JS_FreeValue(jsctx, cbd->resolve);
    JS_FreeValue(jsctx, cbd->reject);
    js_free(jsctx, cbd);
    uv_close((uv_handle_t *)t, qz_timer_close_cb);
}

/* Cancel a live timer slot: stop + uv_close (struct freed by the close
 * callback) + free resolve/cbd. Used by js_pal_timer_stop and by context.c
 * cleanup. Safe when the handle slot is NULL. */
void qz_timer_cancel(qz_ctx_t *cctx, int idx)
{
    JSContext *jsctx = cctx->jsctx;
    if (cctx->handles[idx]) {
        uv_timer_stop((uv_timer_t *)cctx->handles[idx]);
        uv_close((uv_handle_t *)cctx->handles[idx], qz_timer_close_cb);
        cctx->handles[idx] = NULL;
    }
    if (!JS_IsUndefined(cctx->timer_resolves[idx])) {
        JS_FreeValue(jsctx, cctx->timer_resolves[idx]);
        cctx->timer_resolves[idx] = JS_UNDEFINED;
    }
    if (cctx->timer_cbds[idx]) {
        qz_free_cb_data(jsctx, cctx->timer_cbds[idx]);
        cctx->timer_cbds[idx] = NULL;
    }
}

/* ================================================================
 * Sync primitives
 * ================================================================ */

/* pal.nativeEvalScript(code, filename) → value
 *
 * Evaluate source with an explicit source name. JS eval cannot name its own
 * source (quickjs-ng pins indirect eval's source name to "<input>"), so when the
 * host takes "the contents of some file" as a string and feeds it to the runtime
 * -- the CLI's {"cmd":"eval"} channel -- stack frames / Error().stack / debugger
 * breakpoints all record <input>. And breakpoints are matched by exact strcmp on
 * JS_Eval's source name (qz_debug.h: "the host must eval with the real source
 * path"), so breakpoints set on the real path never hit. Pass the file name the
 * string came from and the engine names this evaluation with it.
 *
 * - filename omitted / undefined / null → "<input>" (same as the old (0, eval)).
 * - Runs with *script* semantics (JS_EVAL_TYPE_GLOBAL, top-level var/functions go
 *   global), like node running a file; indirect eval opens a separate variable
 *   environment for strict code, and that semantics stays on the nameless call
 *   (-e / REPL).
 * - Thrown exceptions propagate unchanged (the caller's try/catch gets the same
 *   Error). */
static JSValue js_pal_native_eval_script(JSContext *ctx, JSValueConst this_val,
                                          int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "nativeEvalScript requires at least 1 argument: code");

    size_t len = 0;
    const char *code = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!code)
        return JS_EXCEPTION;

    const char *file = NULL;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        file = JS_ToCString(ctx, argv[1]);
        if (!file) {
            JS_FreeCString(ctx, code);
            return JS_EXCEPTION;
        }
    }

    JSValue ret = JS_Eval(ctx, code, len, file ? file : "<input>",
                          JS_EVAL_TYPE_GLOBAL);
    JS_FreeCString(ctx, code);
    if (file) JS_FreeCString(ctx, file);
    return ret;   /* JS_EXCEPTION propagates as is: the caller's try/catch gets the same Error */
}

/* pal.asyncContextGet() -> the current async context (the engine propagates it
 * across promise reactions). The value lives in a hidden global slot; qzjs's JS
 * layer wraps it as qzjs.asyncContext. */
static JSValue js_pal_async_context_get(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    /* Engine patch stores propagated async contexts on this global slot. */
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue v = JS_GetPropertyStr(ctx, global, "__qz_async_context__");
    JS_FreeValue(ctx, global);
    return v;
}

static JSValue js_pal_async_context_set(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    if (argc < 1) return JS_ThrowTypeError(ctx, "asyncContextSet requires a value");
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue prev = JS_GetPropertyStr(ctx, global, "__qz_async_context__");
    if (JS_SetPropertyStr(ctx, global, "__qz_async_context__", JS_DupValue(ctx, argv[0])) < 0) {
        JS_FreeValue(ctx, prev);
        JS_FreeValue(ctx, global);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, global);
    return prev;
}

static JSValue js_pal_time_now(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) {
        return JS_ThrowTypeError(ctx, "pal.time_now not available");
    }
    return JS_NewFloat64(ctx, (double)uv_now(&rt->loop));
}

static JSValue js_pal_hrtime(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) {
        return JS_ThrowTypeError(ctx, "pal.hrtime not available");
    }
    return JS_NewFloat64(ctx, (double)uv_hrtime());
}

static JSValue js_pal_log(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    int32_t level = 0; /* default: info */
    const char *msg = "";
    int msg_needs_free = 0;

    if (argc >= 1) {
        if (JS_ToInt32(ctx, &level, argv[0]) < 0) {
            return JS_EXCEPTION;
        }
    }
    if (argc >= 2) {
        msg = JS_ToCString(ctx, argv[1]);
        if (!msg) {
            return JS_EXCEPTION;
        }
        msg_needs_free = 1;
    }

    /* Web runtime console behavior: log/info/debug → stdout; warn/error → stderr.
     * The [qzjs:N] prefix is dropped to match node/deno console output.
     * fflush makes output visible immediately even with fully buffered pipes or
     * redirection -- otherwise a long-running server process (live listener,
     * non-empty loop) would keep its output buffered until exit flushed it. */
    FILE *out = (level >= 2) ? stderr : stdout;
    fprintf(out, "%s\n", msg);
    fflush(out);

    if (msg_needs_free) {
        JS_FreeCString(ctx, msg);
    }

    return JS_UNDEFINED;
}

/* ================================================================
 * Timer start / stop
 * ================================================================ */

static JSValue js_pal_timer_stop(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) {
        return JS_ThrowTypeError(ctx, "pal.timer_stop not available");
    }
    qz_ctx_t *cctx = get_ctx_from_jsctx(rt, ctx);
    if (!cctx) {
        return JS_ThrowTypeError(ctx, "pal.timer_stop not available");
    }

    if (argc < 1) {
        return JS_ThrowTypeError(ctx, "timer_stop requires handle argument");
    }

    int32_t handle_idx;
    if (JS_ToInt32(ctx, &handle_idx, argv[0]) < 0) {
        return JS_EXCEPTION;
    }

    /* Validate handle index */
    if (handle_idx < 0 || handle_idx >= cctx->handle_count) {
        return JS_ThrowRangeError(ctx, "invalid timer handle");
    }

    if (cctx->handles[handle_idx]) {
        qz_timer_cancel(cctx, handle_idx);
    }

    return JS_UNDEFINED;
}

static JSValue js_pal_timer_start(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) {
        return JS_ThrowTypeError(ctx, "pal.timer_start not available");
    }
    qz_ctx_t *cctx = get_ctx_from_jsctx(rt, ctx);
    if (!cctx) {
        return JS_ThrowTypeError(ctx, "pal.timer_start not available");
    }

    if (argc < 2) {
        return JS_ThrowTypeError(ctx, "timer_start requires delay_ms and repeat arguments");
    }

    double delay_ms;
    int32_t repeat;

    if (JS_ToFloat64(ctx, &delay_ms, argv[0]) < 0) {
        return JS_EXCEPTION;
    }
    if (JS_ToInt32(ctx, &repeat, argv[1]) < 0) {
        return JS_EXCEPTION;
    }

    /* Create promise capability */
    JSValue resolving_funcs[2];
    JSValue promise = JS_NewPromiseCapability(ctx, resolving_funcs);
    if (JS_IsException(promise)) {
        return JS_EXCEPTION;
    }

    /* Dup resolve for timer_resolves; alloc_cb_data takes ownership of originals */
    JSValue resolve_dup = JS_DupValue(ctx, resolving_funcs[0]);

    /* Allocate callback data — takes ownership of resolving_funcs */
    qz_cb_data_t *cbd = alloc_cb_data(cctx, resolving_funcs[0], resolving_funcs[1], rt);
    if (!cbd) {
        JS_FreeValue(ctx, resolve_dup);
        JS_FreeValue(ctx, resolving_funcs[0]);
        JS_FreeValue(ctx, resolving_funcs[1]);
        return JS_ThrowOutOfMemory(ctx);
    }
    cbd->repeat = repeat;

    /* Allocate + arm the uv timer on the qzjs thread's loop */
    uv_timer_t *t = (uv_timer_t *)malloc(sizeof *t);
    if (!t) {
        JS_FreeValue(ctx, resolve_dup);
        qz_free_cb_data(ctx, cbd);
        return JS_ThrowOutOfMemory(ctx);
    }
    memset(t, 0, sizeof *t);
    t->data = cbd;
    if (uv_timer_init(&rt->loop, t) != 0) {
        free(t);
        JS_FreeValue(ctx, resolve_dup);
        qz_free_cb_data(ctx, cbd);
        return JS_ThrowOutOfMemory(ctx);
    }
    uint64_t timeout = (uint64_t)delay_ms;
    uint64_t interval = repeat ? timeout : 0;
    if (uv_timer_start(t, qz_timer_cb, timeout, interval) != 0) {
        uv_close((uv_handle_t *)t, qz_timer_close_cb);
        JS_FreeValue(ctx, resolve_dup);
        qz_free_cb_data(ctx, cbd);
        return JS_ThrowTypeError(ctx, "failed to start timer");
    }

    /* Find a free handle slot (reuse NULL slots) */
    int idx = -1;
    for (int i = 0; i < cctx->handle_count; i++) {
        if (cctx->handles[i] == NULL) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        if (cctx->handle_count >= QZ_MAX_HANDLES) {
            uv_close((uv_handle_t *)t, qz_timer_close_cb);
            JS_FreeValue(ctx, resolve_dup);
            qz_free_cb_data(ctx, cbd);
            return JS_ThrowRangeError(ctx, "too many timers");
        }
        idx = cctx->handle_count;
        cctx->handle_count++;
    }

    cctx->handles[idx] = t;
    cctx->timer_resolves[idx] = resolve_dup;
    cctx->timer_cbds[idx] = cbd;
    cbd->handle_idx = idx;

    /* Return {handle: number, promise: Promise} so polyfill can both
     * call timerStop(handle) and await the promise. */
    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj)) {
        qz_timer_cancel(cctx, idx);
        JS_FreeValue(ctx, promise);
        return JS_EXCEPTION;
    }
    JS_SetPropertyStr(ctx, obj, "handle", JS_NewInt32(ctx, idx));
    JS_SetPropertyStr(ctx, obj, "promise", promise);

    return obj;
}

/* ================================================================
 * Path traversal guard
 * ================================================================ */

/*
 * Validate that a file path does not contain path traversal sequences.
 * Returns true if the path is safe, false if it contains traversal.
 *
 * Blocks:
 *   - ".." path components (parent directory escape)
 *   - Null bytes (path truncation attacks)
 *   - Leading "/" is allowed (absolute paths)
 */
static bool bridge_path_allowed_entry(const char *resolved, const char *entry)
{
    if (!resolved || !entry || entry[0] != '/') return false;
    char ent[PATH_MAX];
    struct stat st;
    bool is_dir = false;
    if (realpath(entry, ent)) {
        if (stat(ent, &st) == 0 && S_ISDIR(st.st_mode)) is_dir = true;
    } else {
        if (snprintf(ent, sizeof ent, "%s", entry) >= (int)sizeof ent) return false;
        size_t l = strlen(ent);
        while (l > 1 && ent[l - 1] == '/') ent[--l] = '\0';
    }
    if (strcmp(resolved, ent) == 0) return true;
    size_t n = strlen(ent);
    /* A directory entry allows its subtree; a file entry allows only itself. */
    return is_dir && strncmp(resolved, ent, n) == 0 && resolved[n] == '/';
}

static bool bridge_validate_path(qz_t *rt, const char *path)
{
    if (!path || !*path) return false;

    /* Reject "../" and "..\\" and trailing ".." components. */
    const char *p = path;
    while (*p) {
        if (p[0] == '.' && p[1] == '.') {
            char next = p[2];
            if (next == '\0' || next == '/' || next == '\\')
                return false;
        }
        p++;
    }

    if (!rt || !rt->config.strict_mode) return true;

    /* Strict mode: fs is a whitelist, not a root subtree. Relative paths are
     * rejected (downstream uv_io resolves them against the host CWD, outside
     * the allowlisted paths). */
    if (path[0] != '/') return false;
    if (!rt->strict_fs_allow || !rt->strict_fs_allow[0]) return false;

    char resolved[PATH_MAX];
    if (!realpath(path, resolved)) {
        /* A dangling/looping symlink at the final component makes realpath fail
         * (ENOENT/ELOOP) yet the entry exists; open(O_CREAT) and friends would
         * follow it to a target that never went through the allowlist (write
         * escape). Reject whenever the final component exists without resolving. */
        struct stat lst;
        if (lstat(path, &lst) == 0) return false;
        /* Target may not exist yet (write/mkdir): resolve its parent and append
         * the basename. The ".." components were already rejected above. */
        char dup[PATH_MAX];
        if (snprintf(dup, sizeof dup, "%s", path) >= (int)sizeof dup) return false;
        char *dir = dirname(dup);
        char parent_real[PATH_MAX];
        if (!realpath(dir, parent_real)) return false;
        char base[PATH_MAX];
        if (snprintf(base, sizeof base, "%s", path) >= (int)sizeof base) return false;
        char *slash = strrchr(base, '/');
        const char *name = slash ? slash + 1 : base;
        if (!*name) return false;
        size_t plen = strlen(parent_real);
        if (snprintf(resolved, sizeof resolved, "%s%s%s",
                     parent_real, plen > 1 ? "/" : "", name) >= (int)sizeof resolved)
            return false;
    }

    for (char *const *e = rt->strict_fs_allow; *e; e++) {
        if (bridge_path_allowed_entry(resolved, *e)) return true;
    }
    return false;
}

/* ── Strict-mode network allowlist ──
 * Matching host:port entries against a target. Hosts compare case-insensitively
 * (one trailing dot ignored); an entry starting with "*." matches subdomains
 * only (not the bare suffix). Invalid entries never match (fail closed). */
static int bridge_ascii_ieq(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        unsigned char ca = (unsigned char)a[i], cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + ('a' - 'A'));
        if (ca != cb) return 0;
    }
    return 1;
}

static int bridge_net_host_match(const char *pattern, const char *host)
{
    size_t pl = strlen(pattern), hl = strlen(host);
    if (pl && pattern[pl - 1] == '.') pl--;
    if (hl && host[hl - 1] == '.') hl--;
    if (pl == 0 || hl == 0) return 0;
    if (pl >= 2 && pattern[0] == '*' && pattern[1] == '.') {
        size_t sl = pl - 1;                 /* ".suffix" */
        if (hl <= sl) return 0;
        if (!bridge_ascii_ieq(host + (hl - sl), pattern + 1, sl)) return 0;
        return host[hl - sl - 1] != '.';    /* needs a non-empty label before the suffix */
    }
    return pl == hl && bridge_ascii_ieq(host, pattern, hl);
}

static int bridge_net_entry_match(const char *entry, const char *host, int port)
{
    if (!entry || !*entry) return 0;
    const char *colon = strrchr(entry, ':');
    if (!colon || colon == entry || !colon[1]) return 0;
    long pv = 0;
    for (const char *c = colon + 1; *c; c++) {
        if (*c < '0' || *c > '9') return 0;
        pv = pv * 10 + (*c - '0');
        if (pv > 65535) return 0;
    }
    if (pv != port) return 0;
    size_t hlen = (size_t)(colon - entry);
    if (hlen == 0 || hlen >= 256) return 0;
    char pat[256];
    memcpy(pat, entry, hlen);
    pat[hlen] = '\0';
    return bridge_net_host_match(pat, host);
}

int qz_net_allowed(qz_t *rt, const char *host, int port)
{
    if (!rt || !rt->config.strict_mode) return 1;
    if (!host || !*host || port <= 0 || port > 65535) return 0;
    if (!rt->strict_net_allow || !rt->strict_net_allow[0]) return 0;
    for (char *const *e = rt->strict_net_allow; *e; e++)
        if (bridge_net_entry_match(*e, host, port)) return 1;
    return 0;
}

/* Extract host/port for the strict gate from an absolute URL. Only the
 * schemes the runtime issues requests for (http/https/ws/wss) parse; any
 * malformed or unsupported URL returns false so the gate fails closed. */
static int bridge_url_host_port(const char *url, char *host, size_t hostcap, int *out_port)
{
    if (!url) return 0;
    const char *sep = strstr(url, "://");
    if (!sep || sep == url) return 0;
    size_t sl = (size_t)(sep - url);
    int defport;
    if (sl == 4 && bridge_ascii_ieq(url, "http", 4)) defport = 80;
    else if (sl == 5 && bridge_ascii_ieq(url, "https", 5)) defport = 443;
    else if (sl == 2 && bridge_ascii_ieq(url, "ws", 2)) defport = 80;
    else if (sl == 3 && bridge_ascii_ieq(url, "wss", 3)) defport = 443;
    else return 0;

    const char *p = sep + 3;
    const char *end = p + strcspn(p, "/?#");
    const char *at = NULL;
    for (const char *q = p; q < end; q++) if (*q == '@') at = q;
    if (at) p = at + 1;
    if (p >= end) return 0;

    const char *hstart = p, *hend = end, *pstart = NULL, *pend = NULL;
    if (*p == '[') {
        const char *rb = memchr(p, ']', (size_t)(end - p));
        if (!rb) return 0;
        hend = rb + 1;
        if (hend < end) {
            if (*hend != ':') return 0;
            pstart = hend + 1;
            pend = end;
        }
    } else {
        const char *colon = NULL;
        for (const char *q = p; q < end; q++) if (*q == ':') colon = q;
        if (colon) { hend = colon; pstart = colon + 1; pend = end; }
    }
    if (hend <= hstart) return 0;
    size_t hl = (size_t)(hend - hstart);
    if (hl >= hostcap) return 0;
    memcpy(host, hstart, hl);
    host[hl] = '\0';

    int port = defport;
    if (pstart) {
        if (pstart >= pend) return 0;
        int v = 0;
        for (const char *c = pstart; c < pend; c++) {
            if (*c < '0' || *c > '9') return 0;
            v = v * 10 + (*c - '0');
            if (v > 65535) return 0;
        }
        if (v <= 0) return 0;
        port = v;
    }
    *out_port = port;
    return 1;
}

static int bridge_net_url_allowed(qz_t *rt, const char *url)
{
    if (!rt || !rt->config.strict_mode) return 1;
    char host[256];
    int port = 0;
    if (!bridge_url_host_port(url, host, sizeof host, &port)) return 0;
    return qz_net_allowed(rt, host, port);
}

/* ================================================================
 * Async primitives — direct uv_io_* calls (execution model A)
 *
 * Each wrapper: JS_ToCString args → JS_NewPromiseCapability → alloc_cb_data
 * (takes ownership of resolve/reject) → call the uv_io entry, then free the
 * C strings. The uv_io done callback fires on the qzjs thread's loop and
 * JS_Calls resolve/reject directly — no deferred-queue relay. Defaults,
 * validation and level mapping stay in the polyfill JS or the uv_io
 * implementation (thin-bridge rule).
 * ================================================================ */

/* Shared done callback for the non-streaming ops. status==0 resolves with the
 * payload string (or an empty string when there is no payload); status<0
 * rejects with the payload, or "unknown error" when there is none. Frees the
 * qz_cb_data_t and releases resolve/reject. */
static void bridge_io_done(void *opaque, int status, const char *data, size_t len)
{
    qz_cb_data_t *cd = (qz_cb_data_t *)opaque;
    JSContext *ctx = cd->ctx->jsctx;
    JSValue fn = (status == 0) ? cd->resolve : cd->reject;
    JSValue result;

    if (status == 0) {
        result = JS_NewStringLen(ctx, data ? data : "", data ? len : 0);
    } else if (data) {
        result = JS_NewStringLen(ctx, data, len);
    } else {
        result = JS_NewString(ctx, "unknown error");
    }

    if (!JS_IsException(result)) {
        qz_js_call_cleanup(ctx, fn, JS_UNDEFINED, 1, &result);
    }
    JS_FreeValue(ctx, result);

    qz_free_cb_data(ctx, cd);
}


/* Zero-copy fsReadBinary: uv_io provisions the destination buffer after open
 * (with the file size) and libuv reads straight into a JS ArrayBuffer's
 * backing store — the resolved promise hands out that same buffer, no copy.
 * The zc state carries the stashed JSValue; it is malloc'd (not js_malloc)
 * because its lifetime is owned by the async op, and all JS touchpoints
 * (alloc/free_fn/done) run on the qzjs loop thread. */
typedef struct {
    JSContext *ctx;
    qz_cb_data_t *cbd;
    JSValue ab;      /* stashed ArrayBuffer; consumed on success */
    int zc_valid;    /* cleared when uv_io releases the backing */
} bridge_zc_t;

/* JSReallocArrayBufferDataFunc shim: size==0 frees the backing (engine
 * finalizer / detach); otherwise resize via QuickJS allocator. */
static void *bridge_zc_ab_realloc(JSRuntime *rt, void *opaque, void *ptr, size_t size)
{
    (void)rt;
    (void)opaque;
    if (size == 0) {
        free(ptr);
        return NULL;
    }
    return realloc(ptr, size);
}

static void *bridge_zc_alloc(void *ud, size_t size, void **owner)
{
    bridge_zc_t *zc = (bridge_zc_t *)ud;
    /* Plain malloc + JS_NewArrayBuffer(realloc_func=bridge_zc_ab_realloc):
     * the engine's finalizer releases the backing once the JSValue is
     * collected. Fixed-size: max_len=0. */
    uint8_t *buf = (uint8_t *)malloc(size);
    if (!buf)
        return NULL;
    JSValue ab = JS_NewArrayBuffer(zc->ctx, buf, size, 0, bridge_zc_ab_realloc, NULL, false);
    if (JS_IsException(ab)) {
        free(buf);
        return NULL;
    }
    zc->ab = ab;
    zc->zc_valid = 1;
    *owner = zc;
    return buf;
}

static void bridge_zc_free(void *ud, void *owner)
{
    (void)owner;
    bridge_zc_t *zc = (bridge_zc_t *)ud;
    JS_FreeValue(zc->ctx, zc->ab);
    zc->ab = JS_UNDEFINED;
    zc->zc_valid = 0;
}

static void bridge_io_done_binary_zc(void *opaque, int status, const char *data, size_t len)
{
    bridge_zc_t *zc = (bridge_zc_t *)opaque;
    qz_cb_data_t *cd = zc->cbd;
    JSContext *ctx = zc->ctx;
    JSValue fn = (status == 0) ? cd->resolve : cd->reject;
    JSValue result;

    if (status == 0 && zc->zc_valid) {
        result = zc->ab;         /* hand the backing to the promise */
        zc->ab = JS_UNDEFINED;
    } else if (status == 0) {
        result = JS_NewArrayBufferCopy(ctx, (const uint8_t *)(data ? data : ""), data ? len : 0);
    } else if (data) {
        result = JS_NewStringLen(ctx, data, len);
    } else {
        result = JS_NewString(ctx, "unknown error");
    }

    if (!JS_IsException(result)) {
        qz_js_call_cleanup(ctx, fn, JS_UNDEFINED, 1, &result);
    }
    JS_FreeValue(ctx, result);
    qz_free_cb_data(ctx, cd);
    free(zc);
}

/* storage_get done callback: found → resolve the stored string; not-found →
 * resolve null (storage.js contract: a miss is a normal result, not a
 * rejection); other errors → reject. */
static void storage_get_done(void *opaque, int status, const char *data, size_t len)
{
    qz_cb_data_t *cd = (qz_cb_data_t *)opaque;
    JSContext *ctx = cd->ctx->jsctx;
    JSValue fn = cd->resolve;
    JSValue result;

    if (status == QZ_ERR_NOT_FOUND) {
        result = JS_NULL;
    } else if (status == 0) {
        result = JS_NewStringLen(ctx, data ? data : "", data ? len : 0);
    } else {
        fn = cd->reject;
        result = JS_NewStringLen(ctx, data ? data : "storage error",
                                 data ? len : 13);
    }

    if (!JS_IsException(result)) {
        qz_js_call_cleanup(ctx, fn, JS_UNDEFINED, 1, &result);
    }
    JS_FreeValue(ctx, result);

    qz_free_cb_data(ctx, cd);
}

/* Streaming HTTP — the ops->user_data passed to uv_io_http_request_stream.
 * bridge_stream_on_end frees bs; uv_io guarantees on_end fires exactly once
 * per op (every completion / error / abort path terminates in on_end). */
typedef struct bridge_stream_ctx_s {
    JSContext *ctx;
    JSValue on_headers;
    JSValue on_data;
    JSValue on_end;
} bridge_stream_ctx_t;

static void bridge_stream_on_headers(void *ud, int status, const char *headers_json)
{
    bridge_stream_ctx_t *bs = (bridge_stream_ctx_t *)ud;
    if (!JS_IsFunction(bs->ctx, bs->on_headers)) {
        return;
    }
    JSValue args[2];
    args[0] = JS_NewInt32(bs->ctx, status);
    args[1] = JS_NewString(bs->ctx, headers_json ? headers_json : "{}");
    if (JS_IsException(args[1])) {
        JS_FreeValue(bs->ctx, args[0]);
        JS_FreeValue(bs->ctx, args[1]);
        return;
    }
    qz_js_call_cleanup(bs->ctx, bs->on_headers, JS_UNDEFINED, 2, args);
    JS_FreeValue(bs->ctx, args[0]);
    JS_FreeValue(bs->ctx, args[1]);
}

static void bridge_stream_on_data(void *ud, const char *data, size_t len)
{
    bridge_stream_ctx_t *bs = (bridge_stream_ctx_t *)ud;
    if (!JS_IsFunction(bs->ctx, bs->on_data)) {
        return;
    }
    JSValue buf = JS_NewArrayBufferCopy(bs->ctx, (const uint8_t *)data, len);
    if (JS_IsException(buf)) {
        JS_FreeValue(bs->ctx, buf);
        return;
    }
    qz_js_call_cleanup(bs->ctx, bs->on_data, JS_UNDEFINED, 1, &buf);
    JS_FreeValue(bs->ctx, buf);
}

static void bridge_stream_on_end(void *ud, int error_status, const char *error_msg)
{
    bridge_stream_ctx_t *bs = (bridge_stream_ctx_t *)ud;
    if (JS_IsFunction(bs->ctx, bs->on_end)) {
        JSValue argv[2];
        argv[0] = JS_NewInt32(bs->ctx, error_status);
        /* Second arg = diagnostic string. Back-compat: JS callbacks written
         * for the old 1-arg signature just ignore it. */
        argv[1] = (error_msg && *error_msg) ? JS_NewString(bs->ctx, error_msg)
                                            : JS_NULL;
        qz_js_call_cleanup(bs->ctx, bs->on_end, JS_UNDEFINED, 2, argv);
        JS_FreeValue(bs->ctx, argv[0]);
        JS_FreeValue(bs->ctx, argv[1]);
    }
    JS_FreeValue(bs->ctx, bs->on_headers);
    JS_FreeValue(bs->ctx, bs->on_data);
    JS_FreeValue(bs->ctx, bs->on_end);
    js_free(bs->ctx, bs);
}

static JSValue js_pal_http_request(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) {
        return JS_ThrowTypeError(ctx, "pal.http_request not available");
    }
    qz_ctx_t *cctx = get_ctx_from_jsctx(rt, ctx);
    if (!cctx) {
        return JS_ThrowTypeError(ctx, "pal.http_request not available");
    }
    if (argc < 4) {
        return JS_ThrowTypeError(ctx, "http_request requires url, method, headers, body arguments");
    }

    const char *url = JS_ToCString(ctx, argv[0]);
    const char *method = JS_ToCString(ctx, argv[1]);
    const char *headers = JS_ToCString(ctx, argv[2]);
    if (!url || !method || !headers) {
        if (url) JS_FreeCString(ctx, url);
        if (method) JS_FreeCString(ctx, method);
        if (headers) JS_FreeCString(ctx, headers);
        return JS_EXCEPTION;
    }
    if (!bridge_net_url_allowed(rt, url)) {
        JSValue exc = JS_ThrowTypeError(ctx, "httpRequest denied by strict net_allowlist: %s", url);
        JS_FreeCString(ctx, url);
        JS_FreeCString(ctx, method);
        JS_FreeCString(ctx, headers);
        return exc;
    }

    const char *body = NULL;
    size_t body_len = 0;
    if (!JS_IsUndefined(argv[3]) && !JS_IsNull(argv[3])) {
        body = JS_ToCStringLen(ctx, &body_len, argv[3]);
        if (!body) {
            JS_FreeCString(ctx, url);
            JS_FreeCString(ctx, method);
            JS_FreeCString(ctx, headers);
            return JS_EXCEPTION;
        }
    }

    JSValue resolving_funcs[2];
    JSValue promise = JS_NewPromiseCapability(ctx, resolving_funcs);
    if (JS_IsException(promise)) {
        JS_FreeCString(ctx, url);
        JS_FreeCString(ctx, method);
        JS_FreeCString(ctx, headers);
        if (body) JS_FreeCString(ctx, body);
        return JS_EXCEPTION;
    }

    qz_cb_data_t *cbd = alloc_cb_data(cctx, resolving_funcs[0], resolving_funcs[1], rt);
    if (!cbd) {
        JS_FreeValue(ctx, resolving_funcs[0]);
        JS_FreeValue(ctx, resolving_funcs[1]);
        JS_FreeCString(ctx, url);
        JS_FreeCString(ctx, method);
        JS_FreeCString(ctx, headers);
        if (body) JS_FreeCString(ctx, body);
        return JS_ThrowOutOfMemory(ctx);
    }

    uv_io_http_request(rt, url, method, headers, body, body_len, bridge_io_done, cbd);

    JS_FreeCString(ctx, url);
    JS_FreeCString(ctx, method);
    JS_FreeCString(ctx, headers);
    if (body) JS_FreeCString(ctx, body);

    return promise;
}

static JSValue js_pal_http_request_stream(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) {
        return JS_ThrowTypeError(ctx, "pal.http_request_stream not available");
    }
    if (argc < 7) {
        return JS_ThrowTypeError(ctx, "http_request_stream requires url, method, headers, body, onHeaders, onData, onEnd arguments");
    }

    const char *url = JS_ToCString(ctx, argv[0]);
    const char *method = JS_ToCString(ctx, argv[1]);
    const char *headers = JS_ToCString(ctx, argv[2]);
    if (!url || !method || !headers) {
        if (url) JS_FreeCString(ctx, url);
        if (method) JS_FreeCString(ctx, method);
        if (headers) JS_FreeCString(ctx, headers);
        return JS_EXCEPTION;
    }
    if (!bridge_net_url_allowed(rt, url)) {
        JSValue exc = JS_ThrowTypeError(ctx, "httpRequestStream denied by strict net_allowlist: %s", url);
        JS_FreeCString(ctx, url);
        JS_FreeCString(ctx, method);
        JS_FreeCString(ctx, headers);
        return exc;
    }

    const char *body = NULL;
    size_t body_len = 0;
    int body_is_cstr = 0;
    if (!JS_IsUndefined(argv[3]) && !JS_IsNull(argv[3])) {
        body = (const char *)JS_GetUint8Array(ctx, &body_len, argv[3]);
        if (!body) {
            body = (const char *)JS_GetArrayBuffer(ctx, &body_len, argv[3]);
        }
        if (!body) {
            body = JS_ToCStringLen(ctx, &body_len, argv[3]);
            body_is_cstr = 1;
        }
        if (!body) {
            JS_FreeCString(ctx, url);
            JS_FreeCString(ctx, method);
            JS_FreeCString(ctx, headers);
            return JS_EXCEPTION;
        }
    }

    bridge_stream_ctx_t *bs = (bridge_stream_ctx_t *)js_malloc(ctx, sizeof *bs);
    if (!bs) {
        JS_FreeCString(ctx, url);
        JS_FreeCString(ctx, method);
        JS_FreeCString(ctx, headers);
        if (body_is_cstr) JS_FreeCString(ctx, body);
        return JS_ThrowOutOfMemory(ctx);
    }
    bs->ctx = ctx;
    bs->on_headers = JS_DupValue(ctx, argv[4]);
    bs->on_data = JS_DupValue(ctx, argv[5]);
    bs->on_end = JS_DupValue(ctx, argv[6]);

    qz_io_stream_ops_t ops;
    memset(&ops, 0, sizeof ops);
    ops.on_headers = bridge_stream_on_headers;
    ops.on_data = bridge_stream_on_data;
    ops.on_end = bridge_stream_on_end;
    ops.user_data = bs;

    uint64_t op_id = uv_io_http_request_stream(rt, url, method, headers,
                                               body, body_len, &ops);

    JS_FreeCString(ctx, url);
    JS_FreeCString(ctx, method);
    JS_FreeCString(ctx, headers);
    if (body_is_cstr) JS_FreeCString(ctx, body);

    /* Returns the op id — the abort handle for pal.httpRequestAbort.
     * 0 means the request failed synchronously (no op was created). */
    return JS_NewInt64(ctx, (int64_t)op_id);
}

/* pal.httpRequestAbort(opId): abort a specific in-flight streaming HTTP op.
 * No-op for an unknown/stale id. Runs on the loop thread (JS). */
static JSValue js_pal_http_request_abort(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) {
        return JS_ThrowTypeError(ctx, "pal.http_request_abort not available");
    }
    if (argc < 1 || JS_IsUndefined(argv[0]) || JS_IsNull(argv[0])) {
        return JS_UNDEFINED;
    }
    int64_t op_id = 0;
    if (JS_ToInt64(ctx, &op_id, argv[0]) != 0 || op_id <= 0) {
        return JS_UNDEFINED;
    }
    uv_io_http_abort_by_id(rt, (uint64_t)op_id);
    return JS_UNDEFINED;
 }

/* The six single-argument path/key async ops (fs_read/exists/remove/list +
 * storage_get/del) share a byte-for-byte skeleton: rt/cctx lookup → argc check →
 * ToCString → (optional) path validation → PromiseCapability → alloc_cb_data →
 * launch → release → return promise. The only differences are the error string
 * (opname/argname), whether path validation runs, and the trailing uv_io_* launch
 * and its done callback. launch/done are passed separately to avoid writing a
 * closure per op. storage_get uses storage_get_done (its returned string needs
 * quoting), the rest use bridge_io_done. */
typedef void (*pal_io_launch_t)(qz_t *rt, const char *arg,
                                qz_io_done_t done, void *cbd);
static JSValue pal_path_promise_op(JSContext *ctx, int argc, JSValueConst *argv,
                                   const char *opname, const char *argname,
                                   int validate_path, pal_io_launch_t launch,
                                   qz_io_done_t done)
{
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) {
        return JS_ThrowTypeError(ctx, "pal.%s not available", opname);
    }
    qz_ctx_t *cctx = get_ctx_from_jsctx(rt, ctx);
    if (!cctx) {
        return JS_ThrowTypeError(ctx, "pal.%s not available", opname);
    }
    if (argc < 1) {
        return JS_ThrowTypeError(ctx, "%s requires %s argument", opname, argname);
    }

    const char *arg = JS_ToCString(ctx, argv[0]);
    if (!arg) {
        return JS_EXCEPTION;
    }
    if (validate_path && !bridge_validate_path(rt, arg)) {
        JS_FreeCString(ctx, arg);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }

    JSValue resolving_funcs[2];
    JSValue promise = JS_NewPromiseCapability(ctx, resolving_funcs);
    if (JS_IsException(promise)) {
        JS_FreeCString(ctx, arg);
        return JS_EXCEPTION;
    }

    qz_cb_data_t *cbd = alloc_cb_data(cctx, resolving_funcs[0], resolving_funcs[1], rt);
    if (!cbd) {
        JS_FreeValue(ctx, resolving_funcs[0]);
        JS_FreeValue(ctx, resolving_funcs[1]);
        JS_FreeCString(ctx, arg);
        return JS_ThrowOutOfMemory(ctx);
    }

    launch(rt, arg, done, cbd);

    JS_FreeCString(ctx, arg);
    return promise;
}

static JSValue js_pal_fs_read(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    return pal_path_promise_op(ctx, argc, argv, "fs_read", "path", 1,
                               uv_io_fs_read, bridge_io_done);
}

/* fsReadBinary(path) -> Promise<ArrayBuffer>
 * Async via uv_io_fs_read; resolves with an ArrayBuffer of the raw bytes
 * (binary-safe, unlike the string-returning fsRead). */
static JSValue js_pal_fs_read_binary(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) {
        return JS_ThrowTypeError(ctx, "pal.fs_read_binary not available");
    }
    qz_ctx_t *cctx = get_ctx_from_jsctx(rt, ctx);
    if (!cctx) {
        return JS_ThrowTypeError(ctx, "pal.fs_read_binary not available");
    }
    if (argc < 1) {
        return JS_ThrowTypeError(ctx, "fs_read_binary requires path argument");
    }

    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) {
        return JS_EXCEPTION;
    }
    if (!bridge_validate_path(rt, path)) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }

    JSValue resolving_funcs[2];
    JSValue promise = JS_NewPromiseCapability(ctx, resolving_funcs);
    if (JS_IsException(promise)) {
        JS_FreeCString(ctx, path);
        return JS_EXCEPTION;
    }

    bridge_zc_t *zc = (bridge_zc_t *)malloc(sizeof(*zc));
    if (!zc) {
        JS_FreeValue(ctx, resolving_funcs[0]);
        JS_FreeValue(ctx, resolving_funcs[1]);
        JS_FreeCString(ctx, path);
        return JS_ThrowOutOfMemory(ctx);
    }
    qz_cb_data_t *cbd = alloc_cb_data(cctx, resolving_funcs[0], resolving_funcs[1], rt);
    if (!cbd) {
        free(zc);
        JS_FreeValue(ctx, resolving_funcs[0]);
        JS_FreeValue(ctx, resolving_funcs[1]);
        JS_FreeCString(ctx, path);
        return JS_ThrowOutOfMemory(ctx);
    }
    zc->ctx = ctx;
    zc->cbd = cbd;
    zc->ab = JS_UNDEFINED;
    zc->zc_valid = 0;

    uv_io_fs_read_ex(rt, path, bridge_io_done_binary_zc, zc,
                     bridge_zc_alloc, bridge_zc_free, zc);

    JS_FreeCString(ctx, path);
    return promise;
}

static JSValue js_pal_fs_write(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) {
        return JS_ThrowTypeError(ctx, "pal.fs_write not available");
    }
    qz_ctx_t *cctx = get_ctx_from_jsctx(rt, ctx);
    if (!cctx) {
        return JS_ThrowTypeError(ctx, "pal.fs_write not available");
    }
    if (argc < 2) {
        return JS_ThrowTypeError(ctx, "fs_write requires path and data arguments");
    }

    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) {
        return JS_EXCEPTION;
    }
    if (!bridge_validate_path(rt, path)) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }

    const char *data = NULL;
    size_t data_len = 0;
    if (!JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        data = JS_ToCStringLen(ctx, &data_len, argv[1]);
        if (!data) {
            JS_FreeCString(ctx, path);
            return JS_EXCEPTION;
        }
    }

    JSValue resolving_funcs[2];
    JSValue promise = JS_NewPromiseCapability(ctx, resolving_funcs);
    if (JS_IsException(promise)) {
        JS_FreeCString(ctx, path);
        if (data) JS_FreeCString(ctx, data);
        return JS_EXCEPTION;
    }

    qz_cb_data_t *cbd = alloc_cb_data(cctx, resolving_funcs[0], resolving_funcs[1], rt);
    if (!cbd) {
        JS_FreeValue(ctx, resolving_funcs[0]);
        JS_FreeValue(ctx, resolving_funcs[1]);
        JS_FreeCString(ctx, path);
        if (data) JS_FreeCString(ctx, data);
        return JS_ThrowOutOfMemory(ctx);
    }

    uv_io_fs_write(rt, path, data ? data : "", data ? data_len : 0,
                   bridge_io_done, cbd);

    JS_FreeCString(ctx, path);
    if (data) JS_FreeCString(ctx, data);

    return promise;
}

/* fsMkdir(path) -> Promise<void>. Single-directory creation (non-recursive): the
 * parent must exist; an existing dir reports "already exists", insufficient
 * permissions report "permission denied". */
static JSValue js_pal_fs_mkdir(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    return pal_path_promise_op(ctx, argc, argv, "fs_mkdir", "path", 1,
                               uv_io_fs_mkdir, bridge_io_done);
}

/* fsStat(path) -> Promise<{type:"file"|"directory"|"other", size}>. */
static JSValue js_pal_fs_stat(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    return pal_path_promise_op(ctx, argc, argv, "fs_stat", "path", 1,
                               uv_io_fs_stat, bridge_io_done);
}

/* fsRmdir(path) -> Promise<void>: remove an empty directory. */
static JSValue js_pal_fs_rmdir(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    return pal_path_promise_op(ctx, argc, argv, "fs_rmdir", "path", 1,
                               uv_io_fs_rmdir, bridge_io_done);
}

/* ── fd-level synchronous access (the bottom of createSyncAccessHandle) ──
 * Internal convention: fd is a POSIX descriptor of the host process, the guest
 * only passes it through; reads/writes use pread/pwrite (with offset, no shared
 * file position), truncate/fsync/close map one to one.
 * Data plane: pread returns an ArrayBuffer, pwrite accepts only an ArrayBuffer. */
static JSValue js_pal_fs_open_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (argc < 1) return JS_ThrowTypeError(ctx, "fsOpenSync requires path");
    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    if (!bridge_validate_path(rt, path)) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }
    /* Omitting flags keeps the old behavior (read/write + create if missing) for
       the W3C handle; the Node compatibility layer passes "r"/"w"/"a" strings or
       numeric flags. */
    int flags = O_RDWR | O_CREAT;
    int mode = 0644;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (JS_IsNumber(argv[1])) {
            int32_t num = 0;
            if (JS_ToInt32(ctx, &num, argv[1])) { JS_FreeCString(ctx, path); return JS_EXCEPTION; }
            flags = num;
        } else {
            const char *f = JS_ToCString(ctx, argv[1]);
            if (!f) { JS_FreeCString(ctx, path); return JS_EXCEPTION; }
            if (strcmp(f, "r") == 0) flags = O_RDONLY;
            else if (strcmp(f, "r+") == 0) flags = O_RDWR;
            else if (strcmp(f, "w") == 0) flags = O_WRONLY | O_CREAT | O_TRUNC;
            else if (strcmp(f, "w+") == 0) flags = O_RDWR | O_CREAT | O_TRUNC;
            else if (strcmp(f, "a") == 0) flags = O_WRONLY | O_CREAT | O_APPEND;
            else if (strcmp(f, "a+") == 0) flags = O_RDWR | O_CREAT | O_APPEND;
            else if (strcmp(f, "wx") == 0 || strcmp(f, "xw") == 0) flags = O_WRONLY | O_CREAT | O_TRUNC | O_EXCL;
            else if (strcmp(f, "wx+") == 0 || strcmp(f, "xw+") == 0) flags = O_RDWR | O_CREAT | O_TRUNC | O_EXCL;
            else if (strcmp(f, "ax") == 0 || strcmp(f, "xa") == 0) flags = O_WRONLY | O_CREAT | O_APPEND | O_EXCL;
            else if (strcmp(f, "ax+") == 0 || strcmp(f, "xa+") == 0) flags = O_RDWR | O_CREAT | O_APPEND | O_EXCL;
            else if (strcmp(f, "rs") == 0) flags = O_RDONLY | O_SYNC;
            else if (strcmp(f, "rs+") == 0) flags = O_RDWR | O_SYNC;
            else {
                JS_FreeCString(ctx, f);
                JS_FreeCString(ctx, path);
                return JS_ThrowTypeError(ctx, "fsOpenSync: unknown flags");
            }
            JS_FreeCString(ctx, f);
        }
    }
    if (argc >= 3 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
        int32_t m = 0;
        if (JS_ToInt32(ctx, &m, argv[2])) { JS_FreeCString(ctx, path); return JS_EXCEPTION; }
        mode = m;
    }
    int fd = open(path, flags, mode);
    int open_err = errno;
    if (fd < 0) {
        JSValue e = bridge_throw_fs(ctx, open_err, "open", path);
        JS_FreeCString(ctx, path);
        return e;
    }
    JS_FreeCString(ctx, path);
    return JS_NewInt32(ctx, fd);
}

static JSValue js_pal_fs_pread_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    int32_t fd, len;
    int64_t offset;
    if (argc < 3) return JS_ThrowTypeError(ctx, "fsPreadSync requires fd, offset, length");
    if (JS_ToInt32(ctx, &fd, argv[0]) || JS_ToInt64(ctx, &offset, argv[1]) ||
        JS_ToInt32(ctx, &len, argv[2])) return JS_EXCEPTION;
    if (len < 0) return JS_ThrowRangeError(ctx, "fsPreadSync: bad length");
    char *buf = (char *)js_malloc(ctx, len ? (size_t)len : 1);
    if (!buf) return JS_EXCEPTION;
    ssize_t got = pread(fd, buf, (size_t)len, (off_t)offset);
    if (got < 0) {
        js_free(ctx, buf);
        return JS_ThrowTypeError(ctx, "fsPreadSync: read failed");
    }
    JSValue ret = JS_NewArrayBufferCopy(ctx, (const uint8_t *)buf, (size_t)got);
    js_free(ctx, buf);
    return ret;
}

static JSValue js_pal_fs_pwrite_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    int32_t fd;
    int64_t offset;
    size_t len = 0;
    if (argc < 3) return JS_ThrowTypeError(ctx, "fsPwriteSync requires fd, data, offset");
    if (JS_ToInt32(ctx, &fd, argv[0]) || JS_ToInt64(ctx, &offset, argv[2])) return JS_EXCEPTION;
    uint8_t *data = JS_GetArrayBuffer(ctx, &len, argv[1]);
    if (!data) return JS_ThrowTypeError(ctx, "fsPwriteSync: data must be an ArrayBuffer");
    ssize_t wrote = pwrite(fd, data, len, (off_t)offset);
    if (wrote < 0) return JS_ThrowTypeError(ctx, "fsPwriteSync: write failed");
    return JS_NewInt64(ctx, (int64_t)wrote);
}

static JSValue js_pal_fs_ftruncate_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    int32_t fd;
    int64_t size;
    if (argc < 2) return JS_ThrowTypeError(ctx, "fsFtruncateSync requires fd, size");
    if (JS_ToInt32(ctx, &fd, argv[0]) || JS_ToInt64(ctx, &size, argv[1])) return JS_EXCEPTION;
    if (ftruncate(fd, (off_t)size) != 0) return JS_ThrowTypeError(ctx, "fsFtruncateSync: truncate failed");
    return JS_UNDEFINED;
}

static JSValue js_pal_fs_fsync_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    int32_t fd;
    if (argc < 1) return JS_ThrowTypeError(ctx, "fsFsyncSync requires fd");
    if (JS_ToInt32(ctx, &fd, argv[0])) return JS_EXCEPTION;
    if (fsync(fd) != 0) return JS_ThrowTypeError(ctx, "fsFsyncSync: fsync failed");
    return JS_UNDEFINED;
}

static JSValue js_pal_fs_size_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    int32_t fd;
    struct stat st;
    if (argc < 1) return JS_ThrowTypeError(ctx, "fsSizeSync requires fd");
    if (JS_ToInt32(ctx, &fd, argv[0])) return JS_EXCEPTION;
    if (fstat(fd, &st) != 0) return JS_ThrowTypeError(ctx, "fsSizeSync: fstat failed");
    return JS_NewInt64(ctx, (int64_t)st.st_size);
}

static JSValue js_pal_fs_close_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    int32_t fd;
    if (argc < 1) return JS_ThrowTypeError(ctx, "fsCloseSync requires fd");
    if (JS_ToInt32(ctx, &fd, argv[0])) return JS_EXCEPTION;
    if (close(fd) != 0) return JS_ThrowTypeError(ctx, "fsCloseSync: close failed");
    return JS_UNDEFINED;
}

/* ── Path-level synchronous fs ───────────────────────────────────────
 * The sync surface of qzjs.fs: C provides only capability primitives; Node's
 * argument and error semantics are implemented by the compatibility layer.
 * Failures are uniformly TypeError with strerror and the path in the message. */

/* Node-shaped fs error: code/errno/syscall/path are inspectable, callers branch
 * on code. */
static JSValue bridge_throw_fs(JSContext *ctx, int err, const char *syscall, const char *path)
{
    const char *code = "EIO";
    switch (err) {
    case ENOENT: code = "ENOENT"; break;
    case EACCES: code = "EACCES"; break;
    case EPERM: code = "EPERM"; break;
    case EEXIST: code = "EEXIST"; break;
    case ENOTDIR: code = "ENOTDIR"; break;
    case EISDIR: code = "EISDIR"; break;
    case ENOTEMPTY: code = "ENOTEMPTY"; break;
    case EBADF: code = "EBADF"; break;
    case EINVAL: code = "EINVAL"; break;
    case ESRCH: code = "ESRCH"; break;
    default: break;
    }
    char msg[PATH_MAX + 160];
    if (path) snprintf(msg, sizeof msg, "%s: %s, %s '%s'", code, strerror(err), syscall, path);
    else snprintf(msg, sizeof msg, "%s: %s, %s", code, strerror(err), syscall);
    JSValue e = JS_NewError(ctx);
    JS_SetPropertyStr(ctx, e, "message", JS_NewString(ctx, msg));
    JS_SetPropertyStr(ctx, e, "code", JS_NewString(ctx, code));
    JS_SetPropertyStr(ctx, e, "errno", JS_NewInt32(ctx, -err));
    JS_SetPropertyStr(ctx, e, "syscall", JS_NewString(ctx, syscall));
    if (path) JS_SetPropertyStr(ctx, e, "path", JS_NewString(ctx, path));
    return JS_Throw(ctx, e);
}

static JSValue bridge_stat_object(JSContext *ctx, const struct stat *st)
{
    const char *type = S_ISDIR(st->st_mode) ? "directory"
                     : S_ISREG(st->st_mode) ? "file"
                     : S_ISLNK(st->st_mode) ? "symlink" : "other";
    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj)) return obj;
    JS_SetPropertyStr(ctx, obj, "type", JS_NewString(ctx, type));
    JS_SetPropertyStr(ctx, obj, "size", JS_NewInt64(ctx, (int64_t)st->st_size));
    JS_SetPropertyStr(ctx, obj, "mode", JS_NewInt32(ctx, (int32_t)(st->st_mode & 07777)));
    JS_SetPropertyStr(ctx, obj, "mtimeMs", JS_NewFloat64(ctx, (double)st->st_mtime * 1000.0));
    JS_SetPropertyStr(ctx, obj, "atimeMs", JS_NewFloat64(ctx, (double)st->st_atime * 1000.0));
    JS_SetPropertyStr(ctx, obj, "ctimeMs", JS_NewFloat64(ctx, (double)st->st_ctime * 1000.0));
    JS_SetPropertyStr(ctx, obj, "ino", JS_NewInt64(ctx, (int64_t)st->st_ino));
    JS_SetPropertyStr(ctx, obj, "uid", JS_NewInt32(ctx, (int32_t)st->st_uid));
    JS_SetPropertyStr(ctx, obj, "gid", JS_NewInt32(ctx, (int32_t)st->st_gid));
    JS_SetPropertyStr(ctx, obj, "dev", JS_NewInt64(ctx, (int64_t)st->st_dev));
    JS_SetPropertyStr(ctx, obj, "rdev", JS_NewInt64(ctx, (int64_t)st->st_rdev));
    JS_SetPropertyStr(ctx, obj, "nlink", JS_NewInt64(ctx, (int64_t)st->st_nlink));
    JS_SetPropertyStr(ctx, obj, "blksize", JS_NewInt64(ctx, (int64_t)st->st_blksize));
    JS_SetPropertyStr(ctx, obj, "blocks", JS_NewInt64(ctx, (int64_t)st->st_blocks));
    return obj;
}

static JSValue js_pal_fs_stat_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (argc < 1) return JS_ThrowTypeError(ctx, "fsStatSync requires path");
    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    if (!bridge_validate_path(rt, path)) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }
    int follow = (argc < 2) || JS_ToBool(ctx, argv[1]);
    struct stat st;
    int rc = follow ? stat(path, &st) : lstat(path, &st);
    if (rc != 0) {
        int err = errno;
        JSValue e = bridge_throw_fs(ctx, err, "stat", path);
        JS_FreeCString(ctx, path);
        return e;
    }
    JS_FreeCString(ctx, path);
    return bridge_stat_object(ctx, &st);
}

static JSValue js_pal_fs_fstat_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    int32_t fd;
    struct stat st;
    if (argc < 1) return JS_ThrowTypeError(ctx, "fsFstatSync requires fd");
    if (JS_ToInt32(ctx, &fd, argv[0])) return JS_EXCEPTION;
    if (fstat(fd, &st) != 0) return bridge_throw_fs(ctx, errno, "fstat", NULL);
    return bridge_stat_object(ctx, &st);
}

static JSValue js_pal_fs_exists_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (argc < 1) return JS_ThrowTypeError(ctx, "fsExistsSync requires path");
    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    if (!bridge_validate_path(rt, path)) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }
    int ok = (access(path, F_OK) == 0);
    JS_FreeCString(ctx, path);
    return JS_NewBool(ctx, ok);
}

static JSValue js_pal_fs_mkdir_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (argc < 1) return JS_ThrowTypeError(ctx, "fsMkdirSync requires path");
    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    if (!bridge_validate_path(rt, path)) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }
    int recursive = (argc >= 2) && JS_ToBool(ctx, argv[1]);
    int rc = recursive ? bridge_mkdir_p(path) : mkdir(path, 0755);
    if (rc != 0) {
        int err = errno;
        JSValue e = bridge_throw_fs(ctx, err, "mkdir", path);
        JS_FreeCString(ctx, path);
        return e;
    }
    JS_FreeCString(ctx, path);
    return JS_UNDEFINED;
}

static JSValue js_pal_fs_readdir_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (argc < 1) return JS_ThrowTypeError(ctx, "fsReaddirSync requires path");
    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    if (!bridge_validate_path(rt, path)) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }
    DIR *d = opendir(path);
    if (!d) {
        int err = errno;
        JSValue e = bridge_throw_fs(ctx, err, "scandir", path);
        JS_FreeCString(ctx, path);
        return e;
    }
    JS_FreeCString(ctx, path);
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) { closedir(d); return arr; }
    struct dirent *ent;
    uint32_t i = 0;
    while ((ent = readdir(d)) != NULL) {
        JS_SetPropertyUint32(ctx, arr, i++, JS_NewString(ctx, ent->d_name));
    }
    closedir(d);
    return arr;
}

static JSValue js_pal_fs_remove_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (argc < 1) return JS_ThrowTypeError(ctx, "fsRemoveSync requires path");
    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    if (!bridge_validate_path(rt, path)) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }
    int rc = unlink(path);
    if (rc != 0) {
        int err = errno;
        JSValue e = bridge_throw_fs(ctx, err, "unlink", path);
        JS_FreeCString(ctx, path);
        return e;
    }
    JS_FreeCString(ctx, path);
    return JS_UNDEFINED;
}

static JSValue js_pal_fs_rmdir_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (argc < 1) return JS_ThrowTypeError(ctx, "fsRmdirSync requires path");
    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    if (!bridge_validate_path(rt, path)) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }
    int rc = rmdir(path);
    if (rc != 0) {
        int err = errno;
        JSValue e = bridge_throw_fs(ctx, err, "rmdir", path);
        JS_FreeCString(ctx, path);
        return e;
    }
    JS_FreeCString(ctx, path);
    return JS_UNDEFINED;
}

static JSValue js_pal_fs_rename_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (argc < 2) return JS_ThrowTypeError(ctx, "fsRenameSync requires from, to");
    const char *from = JS_ToCString(ctx, argv[0]);
    if (!from) return JS_EXCEPTION;
    const char *to = JS_ToCString(ctx, argv[1]);
    if (!to) { JS_FreeCString(ctx, from); return JS_EXCEPTION; }
    if (!bridge_validate_path(rt, from) || !bridge_validate_path(rt, to)) {
        JS_FreeCString(ctx, from);
        JS_FreeCString(ctx, to);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }
    int rc = rename(from, to);
    if (rc != 0) {
        int err = errno;
        JSValue e = bridge_throw_fs(ctx, err, "rename", from);
        JS_FreeCString(ctx, from);
        JS_FreeCString(ctx, to);
        return e;
    }
    JS_FreeCString(ctx, from);
    JS_FreeCString(ctx, to);
    return JS_UNDEFINED;
}

static JSValue js_pal_fs_realpath_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (argc < 1) return JS_ThrowTypeError(ctx, "fsRealpathSync requires path");
    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    if (!bridge_validate_path(rt, path)) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }
    char buf[PATH_MAX];
    char *res = realpath(path, buf);
    if (!res) {
        int err = errno;
        JSValue e = bridge_throw_fs(ctx, err, "realpath", path);
        JS_FreeCString(ctx, path);
        return e;
    }
    JS_FreeCString(ctx, path);
    return JS_NewString(ctx, res);
}

static JSValue js_pal_fs_chmod_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    int32_t mode = 0;
    if (argc < 2) return JS_ThrowTypeError(ctx, "fsChmodSync requires path, mode");
    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    if (!bridge_validate_path(rt, path)) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }
    if (JS_ToInt32(ctx, &mode, argv[1])) { JS_FreeCString(ctx, path); return JS_EXCEPTION; }
    int rc = chmod(path, (mode_t)mode);
    if (rc != 0) {
        int err = errno;
        JSValue e = bridge_throw_fs(ctx, err, "chmod", path);
        JS_FreeCString(ctx, path);
        return e;
    }
    JS_FreeCString(ctx, path);
    return JS_UNDEFINED;
}

/* atime/mtime (seconds, fractional allowed) -> struct timeval pair. */
static int bridge_timeval_pair(JSContext *ctx, JSValueConst at, JSValueConst mt, struct timeval times[2])
{
    double vals[2];
    if (JS_ToFloat64(ctx, &vals[0], at) || JS_ToFloat64(ctx, &vals[1], mt)) return -1;
    for (int i = 0; i < 2; i++) {
        /* floor keeps negative pre-epoch times correct: -1.5s -> sec -2, usec 500000. */
        double sec = floor(vals[i]);
        times[i].tv_sec = (time_t)sec;
        times[i].tv_usec = (suseconds_t)((vals[i] - sec) * 1000000.0);
    }
    return 0;
}

/* utimes(path, atime, mtime): seconds since the epoch (fractional allowed),
 * the same unit Node's fs.utimes takes for numbers. */
static JSValue js_pal_fs_utimes_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (argc < 3) return JS_ThrowTypeError(ctx, "fsUtimesSync requires path, atime, mtime");
    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    if (!bridge_validate_path(rt, path)) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }
    struct timeval times[2];
    if (bridge_timeval_pair(ctx, argv[1], argv[2], times)) {
        JS_FreeCString(ctx, path);
        return JS_EXCEPTION;
    }
    int rc = utimes(path, times);
    if (rc != 0) {
        int err = errno;
        JSValue e = bridge_throw_fs(ctx, err, "utimes", path);
        JS_FreeCString(ctx, path);
        return e;
    }
    JS_FreeCString(ctx, path);
    return JS_UNDEFINED;
}

static JSValue js_pal_fs_readlink_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (argc < 1) return JS_ThrowTypeError(ctx, "fsReadlinkSync requires path");
    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    if (!bridge_validate_path(rt, path)) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }
    char buf[PATH_MAX];
    ssize_t n = readlink(path, buf, sizeof(buf) - 1);
    if (n < 0) {
        int err = errno;
        JSValue e = bridge_throw_fs(ctx, err, "readlink", path);
        JS_FreeCString(ctx, path);
        return e;
    }
    JS_FreeCString(ctx, path);
    return JS_NewStringLen(ctx, buf, (size_t)n);
}

/* symlink(target, path): the target is stored verbatim (it need not exist and
 * may point outside the sandbox); the link location is validated. */
static JSValue js_pal_fs_symlink_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (argc < 2) return JS_ThrowTypeError(ctx, "fsSymlinkSync requires target, path");
    const char *target = JS_ToCString(ctx, argv[0]);
    if (!target) return JS_EXCEPTION;
    const char *path = JS_ToCString(ctx, argv[1]);
    if (!path) { JS_FreeCString(ctx, target); return JS_EXCEPTION; }
    if (!bridge_validate_path(rt, path)) {
        JS_FreeCString(ctx, target); JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }
    int rc = symlink(target, path);
    JS_FreeCString(ctx, target);
    if (rc != 0) {
        int err = errno;
        JSValue e = bridge_throw_fs(ctx, err, "symlink", path);
        JS_FreeCString(ctx, path);
        return e;
    }
    JS_FreeCString(ctx, path);
    return JS_UNDEFINED;
}

/* link(existing, newpath): a hard link; both paths are sandbox-validated. */
static JSValue js_pal_fs_link_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (argc < 2) return JS_ThrowTypeError(ctx, "fsLinkSync requires existing, newpath");
    const char *from = JS_ToCString(ctx, argv[0]);
    if (!from) return JS_EXCEPTION;
    const char *to = JS_ToCString(ctx, argv[1]);
    if (!to) { JS_FreeCString(ctx, from); return JS_EXCEPTION; }
    if (!bridge_validate_path(rt, from) || !bridge_validate_path(rt, to)) {
        JS_FreeCString(ctx, from); JS_FreeCString(ctx, to);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }
    int rc = link(from, to);
    if (rc != 0) {
        int err = errno;
        JSValue e = bridge_throw_fs(ctx, err, "link", to);
        JS_FreeCString(ctx, from); JS_FreeCString(ctx, to);
        return e;
    }
    JS_FreeCString(ctx, from); JS_FreeCString(ctx, to);
    return JS_UNDEFINED;
}

static JSValue js_pal_fs_fchmod_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    int32_t fd = 0, mode = 0;
    if (argc < 2) return JS_ThrowTypeError(ctx, "fsFchmodSync requires fd, mode");
    if (JS_ToInt32(ctx, &fd, argv[0]) || JS_ToInt32(ctx, &mode, argv[1])) return JS_EXCEPTION;
    if (fchmod(fd, (mode_t)mode) != 0) return bridge_throw_fs(ctx, errno, "fchmod", NULL);
    return JS_UNDEFINED;
}

static JSValue js_pal_fs_futimes_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    int32_t fd = 0;
    if (argc < 3) return JS_ThrowTypeError(ctx, "fsFutimesSync requires fd, atime, mtime");
    if (JS_ToInt32(ctx, &fd, argv[0])) return JS_EXCEPTION;
    struct timeval times[2];
    if (bridge_timeval_pair(ctx, argv[1], argv[2], times)) return JS_EXCEPTION;
    struct timespec ts[2];   /* futimens is POSIX; futimes is a BSD extension not declared under _POSIX_C_SOURCE */
    for (int i = 0; i < 2; i++) { ts[i].tv_sec = times[i].tv_sec; ts[i].tv_nsec = times[i].tv_usec * 1000; }
    if (futimens(fd, ts) != 0) return bridge_throw_fs(ctx, errno, "futimens", NULL);
    return JS_UNDEFINED;
}

/* chown family: path + numeric uid/gid; lchown does not follow a symlink. */
static int bridge_apply_chown(int rc, JSContext *ctx, const char *syscall, const char *path)
{
    if (rc == 0) { if (path) JS_FreeCString(ctx, path); return 0; }
    int err = errno;
    JSValue e = bridge_throw_fs(ctx, err, syscall, path);
    if (path) JS_FreeCString(ctx, path);
    (void)e;
    return -1;
}
static JSValue js_pal_fs_chown_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    int32_t uid = 0, gid = 0;
    if (argc < 3) return JS_ThrowTypeError(ctx, "fsChownSync requires path, uid, gid");
    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    if (!bridge_validate_path(rt, path)) { JS_FreeCString(ctx, path); return JS_ThrowTypeError(ctx, "Path traversal detected"); }
    if (JS_ToInt32(ctx, &uid, argv[1]) || JS_ToInt32(ctx, &gid, argv[2])) { JS_FreeCString(ctx, path); return JS_EXCEPTION; }
    if (bridge_apply_chown(chown(path, (uid_t)uid, (gid_t)gid), ctx, "chown", path) < 0) return JS_EXCEPTION;
    return JS_UNDEFINED;
}
static JSValue js_pal_fs_lchown_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    int32_t uid = 0, gid = 0;
    if (argc < 3) return JS_ThrowTypeError(ctx, "fsLchownSync requires path, uid, gid");
    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    if (!bridge_validate_path(rt, path)) { JS_FreeCString(ctx, path); return JS_ThrowTypeError(ctx, "Path traversal detected"); }
    if (JS_ToInt32(ctx, &uid, argv[1]) || JS_ToInt32(ctx, &gid, argv[2])) { JS_FreeCString(ctx, path); return JS_EXCEPTION; }
    if (bridge_apply_chown(lchown(path, (uid_t)uid, (gid_t)gid), ctx, "lchown", path) < 0) return JS_EXCEPTION;
    return JS_UNDEFINED;
}
static JSValue js_pal_fs_fchown_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    int32_t fd = 0, uid = 0, gid = 0;
    if (argc < 3) return JS_ThrowTypeError(ctx, "fsFchownSync requires fd, uid, gid");
    if (JS_ToInt32(ctx, &fd, argv[0]) || JS_ToInt32(ctx, &uid, argv[1]) || JS_ToInt32(ctx, &gid, argv[2])) return JS_EXCEPTION;
    if (bridge_apply_chown(fchown(fd, (uid_t)uid, (gid_t)gid), ctx, "fchown", NULL) < 0) return JS_EXCEPTION;
    return JS_UNDEFINED;
}
static JSValue js_pal_getuid(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    return JS_NewInt32(ctx, (int32_t)getuid());
}
static JSValue js_pal_getgid(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    return JS_NewInt32(ctx, (int32_t)getgid());
}

/* os facts: CPU count, memory, uptime, machine and load average. */
static JSValue js_pal_cpu_count(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return JS_NewInt64(ctx, n > 0 ? n : 1);
}
/* navigator.hardwareConcurrency snapshot (qz_config_t.hardware_concurrency;
 * 0 = auto resolved at runtime creation, strict mode = 1). */
static JSValue js_pal_hardware_concurrency(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    unsigned n = rt && rt->hardware_concurrency ? rt->hardware_concurrency : 1;
    return JS_NewInt64(ctx, (int64_t)n);
}
static JSValue js_pal_totalmem(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    struct sysinfo si;
    if (sysinfo(&si) != 0) return JS_NewFloat64(ctx, 0);
    return JS_NewFloat64(ctx, (double)si.totalram * (double)si.mem_unit);
}
static JSValue js_pal_freemem(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    struct sysinfo si;
    if (sysinfo(&si) != 0) return JS_NewFloat64(ctx, 0);
    return JS_NewFloat64(ctx, (double)si.freeram * (double)si.mem_unit);
}
static JSValue js_pal_uptime(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    struct sysinfo si;
    if (sysinfo(&si) != 0) return JS_NewFloat64(ctx, 0);
    return JS_NewFloat64(ctx, (double)si.uptime);
}
static JSValue js_pal_machine(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    struct utsname u;
    if (uname(&u) != 0) return JS_NewString(ctx, "");
    return JS_NewString(ctx, u.machine);
}
static JSValue js_pal_version(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    struct utsname u;
    if (uname(&u) != 0) return JS_NewString(ctx, "");
    return JS_NewString(ctx, u.release);
}
static JSValue js_pal_loadavg(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    double a[3] = { 0, 0, 0 };
    FILE *f = fopen("/proc/loadavg", "r");
    if (f) { if (fscanf(f, "%lf %lf %lf", &a[0], &a[1], &a[2]) != 3) { a[0] = a[1] = a[2] = 0; } fclose(f); }
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) return arr;
    for (int i = 0; i < 3; i++) JS_SetPropertyUint32(ctx, arr, (uint32_t)i, JS_NewFloat64(ctx, a[i]));
    return arr;
}

/* process.cpuUsage(): the process's consumed CPU time in microseconds. */
static JSValue js_pal_cpu_usage(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) != 0) return JS_NewObject(ctx);
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o)) return o;
    int64_t user = (int64_t)ru.ru_utime.tv_sec * 1000000 + ru.ru_utime.tv_usec;
    int64_t system = (int64_t)ru.ru_stime.tv_sec * 1000000 + ru.ru_stime.tv_usec;
    JS_SetPropertyStr(ctx, o, "user", JS_NewInt64(ctx, user));
    JS_SetPropertyStr(ctx, o, "system", JS_NewInt64(ctx, system));
    return o;
}

/* process.resourceUsage(): getrusage fields under Node's names (maxRSS is KiB). */
static JSValue js_pal_resource_usage(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) != 0) return JS_NewObject(ctx);
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o)) return o;
    const struct { const char *name; int64_t value; } fields[] = {
        { "userCPUTime", (int64_t)ru.ru_utime.tv_sec * 1000000 + ru.ru_utime.tv_usec },
        { "systemCPUTime", (int64_t)ru.ru_stime.tv_sec * 1000000 + ru.ru_stime.tv_usec },
        { "maxRSS", (int64_t)ru.ru_maxrss },
        { "sharedMemorySize", (int64_t)ru.ru_ixrss },
        { "unsharedDataSize", (int64_t)ru.ru_idrss },
        { "unsharedStackSize", (int64_t)ru.ru_isrss },
        { "minorPageFault", (int64_t)ru.ru_minflt },
        { "majorPageFault", (int64_t)ru.ru_majflt },
        { "swappedOut", (int64_t)ru.ru_nswap },
        { "fsRead", (int64_t)ru.ru_inblock },
        { "fsWrite", (int64_t)ru.ru_oublock },
        { "ipcSent", (int64_t)ru.ru_msgsnd },
        { "ipcReceived", (int64_t)ru.ru_msgrcv },
        { "signalsCount", (int64_t)ru.ru_nsignals },
        { "voluntaryContextSwitches", (int64_t)ru.ru_nvcsw },
        { "involuntaryContextSwitches", (int64_t)ru.ru_nivcsw },
    };
    for (size_t i = 0; i < sizeof fields / sizeof fields[0]; i++)
        JS_SetPropertyStr(ctx, o, fields[i].name, JS_NewInt64(ctx, fields[i].value));
    return o;
}

/* process.memoryUsage(): the engine's own accounting. QuickJS has no V8-style
 * heap split, so rss/heapTotal/heapUsed all report the allocated bytes. */
static JSValue js_pal_memory_usage(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt || !rt->jsrt) return JS_NewObject(ctx);
    JSMemoryUsage mu;
    JS_ComputeMemoryUsage(rt->jsrt, &mu);
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o)) return o;
    JS_SetPropertyStr(ctx, o, "rss", JS_NewInt64(ctx, (int64_t)mu.malloc_size));
    JS_SetPropertyStr(ctx, o, "heapTotal", JS_NewInt64(ctx, (int64_t)mu.malloc_size));
    JS_SetPropertyStr(ctx, o, "heapUsed", JS_NewInt64(ctx, (int64_t)mu.malloc_size));
    JS_SetPropertyStr(ctx, o, "external", JS_NewInt64(ctx, 0));
    JS_SetPropertyStr(ctx, o, "arrayBuffers", JS_NewInt64(ctx, 0));
    return o;
}
static JSValue js_pal_getppid(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    return JS_NewInt32(ctx, (int32_t)getppid());
}
/* execSync(command): run a shell command, collect stdout and the exit status. */
static JSValue js_pal_exec_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    if (argc < 1) return JS_ThrowTypeError(ctx, "execSync requires command");
    const char *cmd = JS_ToCString(ctx, argv[0]);
    if (!cmd) return JS_EXCEPTION;
    FILE *f = popen(cmd, "r");
    if (!f) { JS_FreeCString(ctx, cmd); return bridge_throw_fs(ctx, errno, "popen", NULL); }
    size_t cap = 4096, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) { pclose(f); JS_FreeCString(ctx, cmd); return JS_ThrowOutOfMemory(ctx); }
    for (;;) {
        if (len == cap) { cap *= 2; char *nb = (char *)realloc(buf, cap); if (!nb) break; buf = nb; }
        size_t n = fread(buf + len, 1, cap - len, f);
        len += n;
        if (n == 0) break;
    }
    int st = pclose(f);
    JS_FreeCString(ctx, cmd);
    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj)) { free(buf); return obj; }
    JS_SetPropertyStr(ctx, obj, "stdout", JS_NewStringLen(ctx, buf, len));
    JS_SetPropertyStr(ctx, obj, "status", JS_NewInt32(ctx, WIFEXITED(st) ? WEXITSTATUS(st) : -1));
    free(buf);
    return obj;
}

static JSValue js_pal_fs_statfs_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (argc < 1) return JS_ThrowTypeError(ctx, "fsStatfsSync requires path");
    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    if (!bridge_validate_path(rt, path)) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }
    struct statfs st;
    if (statfs(path, &st) != 0) {
        int err = errno;
        JSValue e = bridge_throw_fs(ctx, err, "statfs", path);
        JS_FreeCString(ctx, path);
        return e;
    }
    JS_FreeCString(ctx, path);
    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj)) return obj;
    JS_SetPropertyStr(ctx, obj, "type", JS_NewInt64(ctx, (int64_t)st.f_type));
    JS_SetPropertyStr(ctx, obj, "bsize", JS_NewInt64(ctx, (int64_t)st.f_bsize));
    JS_SetPropertyStr(ctx, obj, "blocks", JS_NewInt64(ctx, (int64_t)st.f_blocks));
    JS_SetPropertyStr(ctx, obj, "bfree", JS_NewInt64(ctx, (int64_t)st.f_bfree));
    JS_SetPropertyStr(ctx, obj, "bavail", JS_NewInt64(ctx, (int64_t)st.f_bavail));
    JS_SetPropertyStr(ctx, obj, "files", JS_NewInt64(ctx, (int64_t)st.f_files));
    JS_SetPropertyStr(ctx, obj, "ffree", JS_NewInt64(ctx, (int64_t)st.f_ffree));
    return obj;
}
static JSValue js_pal_exec_path(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    char buf[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n < 0) return JS_NewString(ctx, "");
    return JS_NewStringLen(ctx, buf, (size_t)n);
}
static JSValue js_pal_kill(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    int32_t pid = 0, sig = 15;
    if (argc < 1) return JS_ThrowTypeError(ctx, "kill requires pid");
    if (JS_ToInt32(ctx, &pid, argv[0])) return JS_EXCEPTION;
    if (argc > 1 && JS_ToInt32(ctx, &sig, argv[1])) return JS_EXCEPTION;
    if (kill((pid_t)pid, sig) != 0) return bridge_throw_fs(ctx, errno, "kill", NULL);
    return JS_TRUE;
}

/* lutimes: set the symlink's own timestamps (utimensat with AT_SYMLINK_NOFOLLOW). */
static JSValue js_pal_fs_lutimes_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (argc < 3) return JS_ThrowTypeError(ctx, "fsLutimesSync requires path, atime, mtime");
    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    if (!bridge_validate_path(rt, path)) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }
    struct timeval tv[2];
    if (bridge_timeval_pair(ctx, argv[1], argv[2], tv)) { JS_FreeCString(ctx, path); return JS_EXCEPTION; }
    struct timespec ts[2];
    for (int i = 0; i < 2; i++) { ts[i].tv_sec = tv[i].tv_sec; ts[i].tv_nsec = tv[i].tv_usec * 1000; }
    if (utimensat(AT_FDCWD, path, ts, AT_SYMLINK_NOFOLLOW) != 0) {
        int err = errno;
        JSValue e = bridge_throw_fs(ctx, err, "lutimes", path);
        JS_FreeCString(ctx, path);
        return e;
    }
    JS_FreeCString(ctx, path);
    return JS_UNDEFINED;
}

/* mode: numbers follow POSIX (F_OK=0, X_OK=1, W_OK=2, R_OK=4), strings are "rwx" combinations. */
static JSValue js_pal_fs_access_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (argc < 1) return JS_ThrowTypeError(ctx, "fsAccessSync requires path");
    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    if (!bridge_validate_path(rt, path)) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }
    int mode = F_OK;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (JS_IsString(argv[1])) {
            const char *s = JS_ToCString(ctx, argv[1]);
            if (!s) { JS_FreeCString(ctx, path); return JS_EXCEPTION; }
            if (strchr(s, 'r')) mode |= R_OK;
            if (strchr(s, 'w')) mode |= W_OK;
            if (strchr(s, 'x')) mode |= X_OK;
            JS_FreeCString(ctx, s);
        } else {
            int32_t m = 0;
            if (JS_ToInt32(ctx, &m, argv[1])) { JS_FreeCString(ctx, path); return JS_EXCEPTION; }
            mode = m;
        }
    }
    int rc = access(path, mode);
    if (rc != 0) {
        int err = errno;
        JSValue e = bridge_throw_fs(ctx, err, "access", path);
        JS_FreeCString(ctx, path);
        return e;
    }
    JS_FreeCString(ctx, path);
    return JS_UNDEFINED;
}

static JSValue js_pal_fs_read_fd_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    int32_t fd, len;
    if (argc < 2) return JS_ThrowTypeError(ctx, "fsReadFdSync requires fd, length");
    if (JS_ToInt32(ctx, &fd, argv[0]) || JS_ToInt32(ctx, &len, argv[1])) return JS_EXCEPTION;
    if (len < 0) return JS_ThrowRangeError(ctx, "fsReadFdSync: bad length");
    char *buf = (char *)js_malloc(ctx, len ? (size_t)len : 1);
    if (!buf) return JS_EXCEPTION;
    ssize_t got = read(fd, buf, (size_t)len);
    if (got < 0) {
        js_free(ctx, buf);
        return bridge_throw_fs(ctx, errno, "read", NULL);
    }
    JSValue ret = JS_NewArrayBufferCopy(ctx, (const uint8_t *)buf, (size_t)got);
    js_free(ctx, buf);
    return ret;
}

static JSValue js_pal_fs_write_fd_sync(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    int32_t fd;
    size_t len = 0;
    if (argc < 2) return JS_ThrowTypeError(ctx, "fsWriteFdSync requires fd, data");
    if (JS_ToInt32(ctx, &fd, argv[0])) return JS_EXCEPTION;
    uint8_t *data = JS_GetArrayBuffer(ctx, &len, argv[1]);
    if (!data) return JS_ThrowTypeError(ctx, "fsWriteFdSync: data must be an ArrayBuffer");
    ssize_t wrote = write(fd, data, len);
    if (wrote < 0) return bridge_throw_fs(ctx, errno, "write", NULL);
    return JS_NewInt64(ctx, (int64_t)wrote);
}

static JSValue js_pal_fs_exists(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    return pal_path_promise_op(ctx, argc, argv, "fs_exists", "path", 1,
                               uv_io_fs_exists, bridge_io_done);
}

static JSValue js_pal_fs_remove(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    return pal_path_promise_op(ctx, argc, argv, "fs_remove", "path", 1,
                               uv_io_fs_remove, bridge_io_done);
}

static JSValue js_pal_fs_list(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    return pal_path_promise_op(ctx, argc, argv, "fs_list", "path", 1,
                               uv_io_fs_list, bridge_io_done);
}

static JSValue js_pal_storage_get(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    return pal_path_promise_op(ctx, argc, argv, "storage_get", "key", 0,
                               uv_io_storage_get, storage_get_done);
}

static JSValue js_pal_storage_set(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) {
        return JS_ThrowTypeError(ctx, "pal.storage_set not available");
    }
    qz_ctx_t *cctx = get_ctx_from_jsctx(rt, ctx);
    if (!cctx) {
        return JS_ThrowTypeError(ctx, "pal.storage_set not available");
    }
    if (argc < 2) {
        return JS_ThrowTypeError(ctx, "storage_set requires key and value arguments");
    }

    const char *key = JS_ToCString(ctx, argv[0]);
    if (!key) {
        return JS_EXCEPTION;
    }

    const char *value = NULL;
    size_t value_len = 0;
    if (!JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        value = JS_ToCStringLen(ctx, &value_len, argv[1]);
        if (!value) {
            JS_FreeCString(ctx, key);
            return JS_EXCEPTION;
        }
    }

    JSValue resolving_funcs[2];
    JSValue promise = JS_NewPromiseCapability(ctx, resolving_funcs);
    if (JS_IsException(promise)) {
        JS_FreeCString(ctx, key);
        if (value) JS_FreeCString(ctx, value);
        return JS_EXCEPTION;
    }

    qz_cb_data_t *cbd = alloc_cb_data(cctx, resolving_funcs[0], resolving_funcs[1], rt);
    if (!cbd) {
        JS_FreeValue(ctx, resolving_funcs[0]);
        JS_FreeValue(ctx, resolving_funcs[1]);
        JS_FreeCString(ctx, key);
        if (value) JS_FreeCString(ctx, value);
        return JS_ThrowOutOfMemory(ctx);
    }

    uv_io_storage_set(rt, key, value ? value : "", value ? value_len : 0,
                      bridge_io_done, cbd);

    JS_FreeCString(ctx, key);
    if (value) JS_FreeCString(ctx, value);

    return promise;
}

static JSValue js_pal_storage_del(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    return pal_path_promise_op(ctx, argc, argv, "storage_del", "key", 0,
                               uv_io_storage_del, bridge_io_done);
}

/* ================================================================
 * randomBytes(len) — synchronous CSPRNG
 * Returns an ArrayBuffer filled with len random bytes.
 * ================================================================ */

/* cwd(): the host process's working directory. The compat layer seeds its
 * virtual cwd from this, so relative paths resolve where the user launched
 * qzjs (chdir stays virtual inside the layer). */
static JSValue js_pal_cwd(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    char buf[PATH_MAX];
    if (!getcwd(buf, sizeof buf)) return bridge_throw_fs(ctx, errno, "getcwd", NULL);
    return JS_NewString(ctx, buf);
}

static JSValue js_pal_pid(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    return JS_NewInt32(ctx, (int32_t)getpid());
}

/* Raw stdio writes: process.stdout/stderr in the compat layer need exact bytes
 * (console.log would add newlines). Returns the byte count written. */
static JSValue js_pal_write_stream(JSContext *ctx, JSValueConst v, FILE *out)
{
    size_t len = 0;
    const char *s = JS_ToCStringLen(ctx, &len, v);
    if (!s) return JS_EXCEPTION;
    size_t n = fwrite(s, 1, len, out);
    fflush(out);
    JS_FreeCString(ctx, s);
    return JS_NewInt64(ctx, (int64_t)n);
}
static JSValue js_pal_write_stdout(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    if (argc < 1) return JS_ThrowTypeError(ctx, "writeStdout requires text");
    return js_pal_write_stream(ctx, argv[0], stdout);
}
static JSValue js_pal_write_stderr(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    if (argc < 1) return JS_ThrowTypeError(ctx, "writeStderr requires text");
    return js_pal_write_stream(ctx, argv[0], stderr);
}

static JSValue js_pal_random_bytes(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);

    int64_t len = 0;
    if (argc >= 1 && JS_ToInt64(ctx, &len, argv[0])) {
        return JS_EXCEPTION;
    }

    /* Bridge does only JSValue↔C conversion + the byte fill. Input
     * validation (positive length, the 65536-byte cap from the Web Crypto
     * spec) lives in the JS polyfill, not here. */
    if (len <= 0) {
        return JS_ThrowRangeError(ctx, "randomBytes: length must be positive");
    }

    size_t ulen = (size_t)len;
    uint8_t *buf = js_malloc(ctx, ulen);
    if (!buf) {
        return JS_ThrowOutOfMemory(ctx);
    }

    /* Inline: fill from /dev/urandom (no PAL backend in this model) */
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f) {
        js_free(ctx, buf);
        return JS_ThrowTypeError(ctx, "randomBytes: /dev/urandom unavailable");
    }
    size_t got = fread(buf, 1, ulen, f);
    fclose(f);
    if (got != ulen) {
        js_free(ctx, buf);
        return JS_ThrowTypeError(ctx, "randomBytes: short read");
    }

    /* Copy into ArrayBuffer (QuickJS owns the copy) */
    JSValue ab = JS_NewArrayBufferCopy(ctx, buf, ulen);
    js_free(ctx, buf);
    return ab;
}

/* ================================================================
 * MessagePort transfer — global port id allocator (Task: transferable)
 * ================================================================ */

/* Global monotonically increasing port id pool (allocated atomically across
 * threads; 0 is reserved for invalid ids). Each MessageChannel allocates a pair of
 * consecutive ids (id1=port1, id2=port2, an entangled pair).
 * Ids are only cross-thread routing tags; the actual routing is done by the JS
 * polyfill layer.
 * The project is strictly -std=c99 + CMAKE_C_EXTENSIONS OFF: C11 _Atomic cannot be
 * used directly (libuv/quickjs both patch _Atomic into __atomic_* macros). So a plain
 * uint32_t plus builtin atomics (__atomic_fetch_add) is used, see
 * js_pal_port_create. */
static uint32_t g_qz_next_port_id = 1;

/* portCreate() -> {id1, id2}: allocate a pair of globally unique entangled port ids. */
static JSValue js_pal_port_create(JSContext *ctx, JSValueConst this_val,
                                  int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    uint32_t id1 = __atomic_fetch_add(&g_qz_next_port_id, 1, __ATOMIC_RELAXED) + 1;
    uint32_t id2 = __atomic_fetch_add(&g_qz_next_port_id, 1, __ATOMIC_RELAXED) + 1;
    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj)) return JS_EXCEPTION;
    JS_SetPropertyStr(ctx, obj, "id1", JS_NewUint32(ctx, id1));
    JS_SetPropertyStr(ctx, obj, "id2", JS_NewUint32(ctx, id2));
    return obj;
}

/* ================================================================
 * Host message boundary
 * ================================================================ */

static JSValue js_pal_post_message(JSContext *ctx, JSValueConst this_val,
                                   int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) return JS_EXCEPTION;
    if (argc < 1) return JS_UNDEFINED;

    /* JSON-serialize the JS value → C string, then hand it to the outbound funnel
     * (M-P7: host rt = mailbox, main RT child process = uplink channel; the library
     * calls no host functions, and there is no "drop because the host set no
     * callback" branch -- with no consumer it just sits in the mailbox until
     * reclaimed at free). */
    JSValue str = JS_JSONStringify(ctx, argv[0], JS_UNDEFINED, JS_UNDEFINED);
    if (JS_IsException(str)) return JS_EXCEPTION;
    size_t len = 0;
    const char *json = JS_ToCStringLen(ctx, &len, str);
    if (!json) {
        JS_FreeValue(ctx, str);
        return JS_EXCEPTION;
    }

    qz_post_to_host_ex(rt, json, len,
                       QZ_MESSAGE_SOURCE_SCRIPT, QZ_MESSAGE_CONTEXT_MAIN, 0);
    JS_FreeCString(ctx, json);
    JS_FreeValue(ctx, str);
    return JS_UNDEFINED;
}

/* ================================================================
 * Web Worker (Task 4) — parent/worker pal primitives
 * ================================================================ */

/* Synchronous whole-file read (worker.js's new Worker(file://) must load the script
 * synchronously; the polyfill's fs.js readFileSync is unavailable, hence this one
 * sync primitive). */
static JSValue js_pal_fs_read_sync(JSContext *ctx, JSValueConst this_val,
                                   int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (argc < 1) return JS_EXCEPTION;
    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    /* Same ".." traversal guard as the async fs ops — sync reads (worker
     * script loader) must not bypass it. */
    if (!bridge_validate_path(rt, path)) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }

    FILE *f = fopen(path, "rb");
    if (!f) {
        JSValue e = JS_ThrowTypeError(ctx, "fsReadSync: cannot open %s", path);
        JS_FreeCString(ctx, path);
        return e;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "fsReadSync: seek failed");
    }
    long sz = ftell(f);
    if (sz < 0) {
        fclose(f);
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "fsReadSync: ftell failed");
    }
    rewind(f);
    char *buf = (char *)js_malloc(ctx, (size_t)sz + 1);
    if (!buf) {
        fclose(f);
        JS_FreeCString(ctx, path);
        return JS_EXCEPTION;
    }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[got] = '\0';
    JS_FreeCString(ctx, path);
    JSValue ret = JS_NewStringLen(ctx, buf, got);
    js_free(ctx, buf);
    return ret;
}

/* Recursively create a directory chain (mkdir -p), including the final component.
 * Used only by fsWriteSync to pre-create the parent directory (on localStorage's
 * first write to ~/.qzjs/ that directory may not exist yet). */
static int bridge_mkdir_p(const char *dir)
{
    size_t len = strlen(dir);
    if (len == 0) return -1;
    char *tmp = (char *)malloc(len + 2);
    if (!tmp) return -1;
    memcpy(tmp, dir, len + 1);
    /* Append a trailing '/', so the loop below also creates the final directory
     * component (otherwise only ancestors are created) */
    if (tmp[len - 1] != '/') {
        tmp[len] = '/';
        tmp[len + 1] = '\0';
    }
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                free(tmp);
                return -1;
            }
            *p = '/';
        }
    }
    free(tmp);
    return 0;
}

/* Synchronous file write primitive (for localStorage persistence): atomic write
 * -- write a temp file first, then rename.
 * The polyfill's async fs.writeFile cannot finish persisting before setItem
 * returns, hence this sync primitive.
 * Returns void; failures throw TypeError (the caller rolls back in-memory state as
 * needed). */
static JSValue js_pal_fs_write_sync(JSContext *ctx, JSValueConst this_val,
                                    int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (argc < 1) return JS_EXCEPTION;
    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path) return JS_EXCEPTION;
    if (!bridge_validate_path(rt, path)) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "Path traversal detected");
    }

    const char *data = NULL;
    size_t data_len = 0;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        data = JS_ToCStringLen(ctx, &data_len, argv[1]);
        if (!data) {
            JS_FreeCString(ctx, path);
            return JS_EXCEPTION;
        }
    }

    /* Parent directory mkdir -p (it does not exist on the first write to ~/.qzjs/) */
    const char *slash = strrchr(path, '/');
    if (slash && slash != path) {
        size_t dlen = (size_t)(slash - path);
        char *dir = (char *)malloc(dlen + 1);
        if (!dir) {
            JS_FreeCString(ctx, path);
            if (data) JS_FreeCString(ctx, data);
            return JS_ThrowOutOfMemory(ctx);
        }
        memcpy(dir, path, dlen);
        dir[dlen] = '\0';
        int rc = bridge_mkdir_p(dir);
        free(dir);
        if (rc != 0) {
            JS_FreeCString(ctx, path);
            if (data) JS_FreeCString(ctx, data);
            return JS_ThrowTypeError(ctx, "fsWriteSync: cannot create parent dir for %s", path);
        }
    }

    /* Atomic write: write path.tmp, then rename it to path */
    size_t path_len = strlen(path);
    char *tmp_path = (char *)malloc(path_len + 8);
    if (!tmp_path) {
        JS_FreeCString(ctx, path);
        if (data) JS_FreeCString(ctx, data);
        return JS_ThrowOutOfMemory(ctx);
    }
    memcpy(tmp_path, path, path_len);
    memcpy(tmp_path + path_len, ".tmp", 5);   /* includes '\0' */

    FILE *f = fopen(tmp_path, "wb");
    if (!f) {
        JSValue err = JS_ThrowTypeError(ctx, "fsWriteSync: cannot open %s", tmp_path);
        free(tmp_path);
        JS_FreeCString(ctx, path);
        if (data) JS_FreeCString(ctx, data);
        return err;
    }
    size_t n = fwrite(data ? data : "", 1, data ? data_len : 0, f);
    int ferr = fclose(f);
    if (n != (data ? data_len : 0) || ferr != 0) {
        JSValue err = JS_ThrowTypeError(ctx, "fsWriteSync: write failed for %s", tmp_path);
        remove(tmp_path);
        free(tmp_path);
        JS_FreeCString(ctx, path);
        if (data) JS_FreeCString(ctx, data);
        return err;
    }
    if (rename(tmp_path, path) != 0) {
        JSValue err = JS_ThrowTypeError(ctx, "fsWriteSync: rename failed for %s", path);
        remove(tmp_path);
        free(tmp_path);
        JS_FreeCString(ctx, path);
        if (data) JS_FreeCString(ctx, data);
        return err;
    }
    free(tmp_path);
    JS_FreeCString(ctx, path);
    if (data) JS_FreeCString(ctx, data);
    return JS_UNDEFINED;
}

/* pal.localStoragePath() -> string
 * localStorage persistence file path: the QZ_LOCALSTORAGE_FILE environment
 * variable wins, otherwise ~/.qzjs/localstorage.json (persistent across projects;
 * if HOME is unavailable, fall back to .qzjs-localstorage.json in the current
 * directory). */
static JSValue js_pal_local_storage_path(JSContext *ctx, JSValueConst this_val,
                                         int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    const char *env = getenv("QZ_LOCALSTORAGE_FILE");
    if (env && *env) {
        qz_t *rt = qz_get_rt_from_ctx(ctx);
        if (rt && rt->config.strict_mode && !bridge_validate_path(rt, env))
            return JS_ThrowTypeError(ctx, "localStorage path is outside strict fs_allowlist");
        return JS_NewString(ctx, env);
    }
    const char *home = getenv("HOME");
    if (home && *home) {
        size_t n = strlen(home) + strlen("/.qzjs/localstorage.json") + 1;
        char *buf = (char *)malloc(n);
        if (!buf) return JS_ThrowOutOfMemory(ctx);
        snprintf(buf, n, "%s/.qzjs/localstorage.json", home);
        qz_t *rt = qz_get_rt_from_ctx(ctx);
        if (rt && rt->config.strict_mode && !bridge_validate_path(rt, buf)) {
            free(buf);
            return JS_ThrowTypeError(ctx, "localStorage path is outside strict fs_allowlist");
        }
        JSValue ret = JS_NewString(ctx, buf);
        free(buf);
        return ret;
    }
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (rt && rt->config.strict_mode)
        return JS_ThrowTypeError(ctx, "localStorage path is outside strict fs_allowlist");
    return JS_NewString(ctx, ".qzjs-localstorage.json");
}

/* Parent-side pal.spawnWorker: script string → create the worker thread (blocking),
 * return the worker id */
static JSValue js_pal_spawn_worker(JSContext *ctx, JSValueConst this_val,
                                   int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) return JS_EXCEPTION;
    if (argc < 1) return JS_EXCEPTION;
    const char *script = JS_ToCString(ctx, argv[0]);
    if (!script) return JS_EXCEPTION;

    int err = 0;
    qz_worker_t *w = qz_worker_create(rt, script, &err);
    JS_FreeCString(ctx, script);
    if (!w) {
        return JS_ThrowTypeError(ctx, "spawnWorker failed (err %d)", err);
    }
    return JS_NewInt32(ctx, w->id);
}

/* Optional kind argument for pal send primitives (M-P3/M-P4): argv[idx]
 * missing/undefined → MESSAGE. PORT_TRANSFER (port frames) and STORAGE (M-P4
 * single-owner storage proxy replies) are allowed through -- CONTROL is the C-side
 * protocol surface and does not use the JS pal send path. */
static int bridge_kind_arg(JSContext *ctx, int argc, JSValueConst *argv, int idx)
{
    if (argc <= idx || JS_IsUndefined(argv[idx]))
        return IPC_ENV_KIND_MESSAGE;
    int32_t k = IPC_ENV_KIND_MESSAGE;
    if (JS_ToInt32(ctx, &k, argv[idx]) != 0) {
        JS_FreeValue(ctx, JS_GetException(ctx));   /* invalid argument: fall back to MESSAGE, never break the send path */
        return IPC_ENV_KIND_MESSAGE;
    }
    return k == IPC_ENV_KIND_PORT_TRANSFER ? IPC_ENV_KIND_PORT_TRANSFER
         : k == IPC_ENV_KIND_STORAGE      ? IPC_ENV_KIND_STORAGE
                                          : IPC_ENV_KIND_MESSAGE;
}

/* Parent-side pal.workerPost: structured-clone bytes → the worker's inbound queue */
static JSValue js_pal_worker_post(JSContext *ctx, JSValueConst this_val,
                                  int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) return JS_EXCEPTION;
    if (argc < 2) return JS_EXCEPTION;
    int32_t id;
    if (JS_ToInt32(ctx, &id, argv[0]) != 0) return JS_EXCEPTION;
    size_t len = 0;
    const uint8_t *bytes = JS_GetUint8Array(ctx, &len, argv[1]);
    if (!bytes) bytes = JS_GetArrayBuffer(ctx, &len, argv[1]);
    if (!bytes) return JS_ThrowTypeError(ctx, "workerPost: expected bytes");

    qz_worker_t *w = qz_worker_get(rt, id);
    if (!w) return JS_ThrowTypeError(ctx, "workerPost: no worker %d", id);
    qz_worker_post(rt, w, bytes, len,
                     bridge_kind_arg(ctx, argc, argv, 2) == IPC_ENV_KIND_PORT_TRANSFER
                         ? QZ_MSG_FLAG_PORT_TRANSFER : 0);
    return JS_UNDEFINED;
}

/* Parent-side pal.workerTerminate: ask the worker to exit (asynchronous, joined
 * during parent teardown) */
static JSValue js_pal_worker_terminate(JSContext *ctx, JSValueConst this_val,
                                       int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) return JS_EXCEPTION;
    if (argc < 1) return JS_EXCEPTION;
    int32_t id;
    if (JS_ToInt32(ctx, &id, argv[0]) != 0) return JS_EXCEPTION;
    qz_worker_t *w = qz_worker_get(rt, id);
    if (!w) return JS_UNDEFINED;   /* already terminated/nonexistent: idempotent */
    qz_worker_terminate(rt, w);
    return JS_UNDEFINED;
}

#ifndef QZ_USE_MOCK_LIBUV
/* ================================================================
 * Generic process primitives (spawn layering, Phase B)
 *
 * The C layer provides only "start any executable + envelope byte channel
 * (encode/decode still in C)" primitives; Worker semantics are wrapped by the JS
 * layer (polyfill/src/worker.js). A process handle is an integer id registered in
 * rt->proc_handles[], released explicitly by processTerminate (no GC finalizer).
 * ================================================================ */

/* JS string array → C argv (calloc'd array + strdup per element; argv[n]=NULL).
 * Returns NULL for non-array / too long / OOM; *out_n is the number of filled
 * elements (already freed on failure, the caller treats it as 0). The cap guards
 * against calloc abuse from arbitrarily large arrays. */
static char **bridge_js_to_argv(JSContext *ctx, JSValueConst arr, int *out_n)
{
    *out_n = 0;
    JSValue jlen = JS_GetPropertyStr(ctx, arr, "length");
    if (JS_IsException(jlen)) return NULL;
    int32_t n = 0;
    if (JS_ToInt32(ctx, &n, jlen) != 0) {
        JS_FreeValue(ctx, jlen);
        return NULL;
    }
    JS_FreeValue(ctx, jlen);
    if (n <= 0 || n > 4096) return NULL;
    char **argv = (char **)calloc((size_t)n + 1, sizeof(char *));
    if (!argv) return NULL;
    for (int32_t i = 0; i < n; i++) {
        JSValue s = JS_GetPropertyUint32(ctx, arr, (uint32_t)i);
        const char *cs = JS_ToCString(ctx, s);
        JS_FreeValue(ctx, s);
        if (!cs) {
            for (int k = 0; k < i; k++) free(argv[k]);
            free(argv);
            return NULL;
        }
        argv[i] = strdup(cs);
        JS_FreeCString(ctx, cs);
        if (!argv[i]) {
            for (int k = 0; k < i; k++) free(argv[k]);
            free(argv);
            return NULL;
        }
    }
    argv[n] = NULL;
    *out_n = (int)n;
    return argv;
}

static void bridge_free_argv(char **argv, int n)
{
    for (int i = 0; i < n; i++) free(argv[i]);
    free(argv);
}

static bool bridge_argv_push(char **argv, int *k, const char *s)
{
    char *d = strdup(s);
    if (!d) return false;
    argv[(*k)++] = d;
    return true;
}

/* strict mode in an ISOLATED build: the child qzjs-rt process learns its
 * confinement only from argv/env (rt_main.c), and worker.js builds the worker
 * argv without the parent's strict config. Append the parent's copied strict
 * fields here so strict cannot silently degrade across the process boundary.
 * Reuses the element pointers of argv and frees the old array; returns NULL on
 * OOM with the old array still owned by the caller. */
static char **bridge_argv_append_strict(qz_t *rt, char **argv, int n, int *out_n)
{
    int extra = 1; /* --strict */
    if (rt->strict_root) extra += 2;
    if (rt->strict_fs_allow)
        for (char *const *p = rt->strict_fs_allow; *p; p++) extra += 2;
    int env_n = 0;
    if (rt->strict_env_allow)
        for (char *const *p = rt->strict_env_allow; *p; p++) env_n++;
    extra += (env_n > 0 ? env_n : 1) * 2;   /* --env-allow; "" means deny all */
    int net_n = 0;
    if (rt->strict_net_allow)
        for (char *const *p = rt->strict_net_allow; *p; p++) net_n++;
    extra += net_n * 2;
    if (rt->hardware_concurrency > 0) extra += 2;

    char **na = (char **)calloc((size_t)(n + extra + 1), sizeof(char *));
    if (!na) return NULL;
    int k = 0;
    for (int i = 0; i < n; i++) na[k++] = argv[i];

    char hcbuf[32];
    if (rt->hardware_concurrency > 0)
        snprintf(hcbuf, sizeof hcbuf, "%u", rt->hardware_concurrency);

    bool ok = bridge_argv_push(na, &k, "--strict");
    if (ok && rt->strict_root)
        ok = bridge_argv_push(na, &k, "--sandbox-root") &&
             bridge_argv_push(na, &k, rt->strict_root);
    if (ok && rt->strict_fs_allow)
        for (char *const *p = rt->strict_fs_allow; ok && *p; p++)
            ok = bridge_argv_push(na, &k, "--fs-allow") &&
                 bridge_argv_push(na, &k, *p);
    if (ok && env_n > 0) {
        for (char *const *p = rt->strict_env_allow; ok && *p; p++)
            ok = bridge_argv_push(na, &k, "--env-allow") &&
                 bridge_argv_push(na, &k, *p);
    } else if (ok) {
        ok = bridge_argv_push(na, &k, "--env-allow") &&
             bridge_argv_push(na, &k, "");
    }
    if (ok && net_n > 0)
        for (char *const *p = rt->strict_net_allow; ok && *p; p++)
            ok = bridge_argv_push(na, &k, "--net-allow") &&
                 bridge_argv_push(na, &k, *p);
    if (ok && rt->hardware_concurrency > 0)
        ok = bridge_argv_push(na, &k, "--hardware-concurrency") &&
             bridge_argv_push(na, &k, hcbuf);
    if (!ok) {
        for (int i = n; i < k; i++) free(na[i]);
        free(na);
        return NULL;
    }
    na[k] = NULL;
    free(argv);   /* element pointers moved into na */
    *out_n = k;
    return na;
}

static qz_proc_handle_t *bridge_proc_handle_get(qz_t *rt, int id)
{
    for (int i = 0; i < QZ_MAX_PROC_HANDLES; i++) {
        qz_proc_handle_t *h = &rt->proc_handles[i];
        if (h->live && h->id == id) return h;
    }
    return NULL;
}

/* Read callback (parent loop thread = JS thread, so JS_Call is direct): envelope
 * payload → JS callback(Uint8Array, kind, corr); payload=NULL → peer-death/EOF,
 * JS callback(null, kind, 0). kind (M-P3) is passed through verbatim: PORT_TRANSFER
 * frames let the JS port layer do endpoint routing, ordinary frames go to each
 * consumer's application dispatch; corr = STORAGE relay correlation id (always 0
 * for non-STORAGE frames), which the owner's __qz_storage_dispatch__ echoes
 * verbatim in its reply. h points into qz_t's embedded array, so the pointer is
 * always valid (terminate only clears fields, it never frees the array). The JS
 * callback may terminate this handle internally (proc release is an async
 * uv_close), but we never touch h after the callback returns, so no UAF. source is
 * meaningless to this consumer. */
static void bridge_proc_msg_cb(void *user, int8_t kind, int32_t source,
                               int32_t corr,
                               const uint8_t *payload, uint32_t len)
{
    qz_proc_handle_t *h = (qz_proc_handle_t *)user;
    QZ_UNUSED(source);
    if (!h->live || !h->ctx || !h->ctx->jsctx) return;
    JSContext *ctx = h->ctx->jsctx;
    if (!JS_IsFunction(ctx, h->onmsg)) return;
    /* Hold a reference for the duration of JS_Call: the callback may
     * processTerminate this handle (JS_FreeValue h->onmsg drops the refcount to
     * zero). Passing h->onmsg directly would let the function be GC'd inside its
     * own call frame → UAF/heap corruption. dup it, release after the callback
     * returns. */
    JSValue fn = JS_DupValue(ctx, h->onmsg);
    JSValue arg = payload ? JS_NewArrayBufferCopy(ctx, payload, len)
                          : JS_NULL;
    JSValue jkind = JS_NewInt32(ctx, kind);
    JSValue jcorr = JS_NewInt32(ctx, corr);
    if (JS_IsException(arg) || JS_IsException(jkind) ||
        JS_IsException(jcorr)) {
        /* OOM while building the ArrayBuffer: skip this frame. The pending
         * exception must be cleared with JS_GetException, otherwise it pollutes
         * the context -- every later frame's JS_NewArrayBufferCopy / JS_Call
         * returns the same exception immediately, the read callback keeps
         * decoding in C but the JS side never receives another message again
         * (under a flood, rcvd stalls). */
        JS_FreeValue(ctx, JS_GetException(ctx));
        JS_FreeValue(ctx, arg);
        JS_FreeValue(ctx, jkind);
        JS_FreeValue(ctx, jcorr);
        JS_FreeValue(ctx, fn);
        return;
    }
    JSValue args[3] = { arg, jkind, jcorr };
    qz_js_call_cleanup(ctx, fn, JS_UNDEFINED, 3, args);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, arg);
    JS_FreeValue(ctx, jkind);
    JS_FreeValue(ctx, jcorr);
}

/* pal.processSpawn(exe, argv, opts) → int handle id (>0).
 * exe: path to any executable; ""/null → C side auto-resolves qzjs-rt.
 * argv: JS string array (argv[0]=program name; includes child args like --parent-fd 3).
 * opts: { role?: int (default QZ_IPC_ROLE_WORKER), id?: int (default 1),
 *         handshake?: bool (default true) }.
 * Throws InternalError on failure. */
static JSValue js_pal_process_spawn(JSContext *ctx, JSValueConst this_val,
                                    int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) return JS_ThrowInternalError(ctx, "processSpawn: no runtime");
    /* §1.1 tree topology: a worker process may itself spawn child workers (nested
     * spawn). The process backend primitives (socketpair/fork+exec/handshake/read
     * callback) do not depend on "this runtime is the main RT", and a worker runtime
     * holds proc_handles[] and a uv loop too, so it is no longer rejected based on
     * worker_self (THREAD builds are rejected by the ISOLATED guard below). */

#ifndef QZ_PROCESS_MODEL_ISOLATED
    /* THREAD builds have no process backend (§1.4: no silent degradation -- an
     * explicit PROCESS choice errors at the evaluation point instead of quietly
     * falling back to the thread backend). Mock test builds never reach here (no ipc
     * backend). */
    return JS_ThrowInternalError(ctx,
        "processSpawn: QZ_PROCESS_MODEL=THREAD build has no process backend");
#endif

    const char *exe = NULL;
    if (argc >= 1 && !JS_IsNull(argv[0]) && !JS_IsUndefined(argv[0]))
        exe = JS_ToCString(ctx, argv[0]);

    int nargv = 0;
    char **cargv = NULL;
    if (argc >= 2)
        cargv = bridge_js_to_argv(ctx, argv[1], &nargv);
    if (!cargv || nargv <= 0) {
        if (exe) JS_FreeCString(ctx, exe);
        return JS_ThrowTypeError(ctx,
            "processSpawn: argv must be a non-empty string array");
    }

    int role = QZ_IPC_ROLE_WORKER;
    int id = 1;
    int require_handshake = 1;
    /* opts.source → startup source, sent to the child through a pipe (nothing on
     * disk). See the spawn comments. */
    const char *script_src = NULL;
    size_t script_len = 0;
    if (argc >= 3 && JS_IsObject(argv[2])) {
        JSValue jr = JS_GetPropertyStr(ctx, argv[2], "role");
        if (!JS_IsUndefined(jr)) { JS_ToInt32(ctx, &role, jr); }
        JS_FreeValue(ctx, jr);
        JSValue ji = JS_GetPropertyStr(ctx, argv[2], "id");
        if (!JS_IsUndefined(ji)) { JS_ToInt32(ctx, &id, ji); }
        JS_FreeValue(ctx, ji);
        JSValue jh = JS_GetPropertyStr(ctx, argv[2], "handshake");
        if (!JS_IsUndefined(jh)) require_handshake = JS_ToBool(ctx, jh);
        /* opts.source: startup source string. worker.js uses it instead of
         * "write a temp file + pass --script PATH" -- the source goes to the child
         * through a pipe, nothing touches disk. Non-string/missing → NULL (the
         * child uses --script PATH). */
        JSValue jsrc = JS_GetPropertyStr(ctx, argv[2], "source");
        if (!JS_IsUndefined(jsrc) && !JS_IsNull(jsrc)
            && JS_IsString(jsrc)) {
            script_src = JS_ToCStringLen(ctx, &script_len, jsrc);
        }
        JS_FreeValue(ctx, jsrc);
    }

    if (rt->config.strict_mode) {
        int sn = 0;
        char **scargv = bridge_argv_append_strict(rt, cargv, nargv, &sn);
        if (!scargv) {
            if (script_src) JS_FreeCString(ctx, script_src);
            bridge_free_argv(cargv, nargv);
            if (exe) JS_FreeCString(ctx, exe);
            return JS_ThrowOutOfMemory(ctx);
        }
        cargv = scargv;
        nargv = sn;
    }

    qz_proc_t *proc = qz_proc_new();
    if (!proc) {
        bridge_free_argv(cargv, nargv);
        if (exe) JS_FreeCString(ctx, exe);
        return JS_ThrowOutOfMemory(ctx);
    }
    int rc = qz_proc_spawn(rt, proc, exe, cargv, role, id,
                            require_handshake, script_src, script_len,
                            NULL, 0);   /* the worker path sends only source, not bytecode */
    if (script_src) JS_FreeCString(ctx, script_src);
    /* fork+exec completes synchronously inside spawn, cargv is only needed during the call */
    bridge_free_argv(cargv, nargv);
    if (exe) JS_FreeCString(ctx, exe);

    if (rc != 0) {
        qz_proc_free(proc);
        return JS_ThrowInternalError(ctx, "processSpawn: spawn failed (%d)",
                                     rc);
    }

    qz_proc_handle_t *h = NULL;
    for (int i = 0; i < QZ_MAX_PROC_HANDLES; i++) {
        if (!rt->proc_handles[i].live) { h = &rt->proc_handles[i]; break; }
    }
    if (!h) {
        qz_proc_terminate(proc, 0);
        qz_proc_free(proc);
        return JS_ThrowInternalError(ctx,
            "processSpawn: too many process handles");
    }
    h->live = 1;
    h->proc = proc;
    h->ctx = get_ctx_from_jsctx(rt, ctx);
    h->onmsg = JS_UNDEFINED;
    h->id = (int)(++rt->proc_handle_seq);
    /* CTL-1: this process is a runtime (main RT or parent worker) -- command-class
     * CONTROL arriving on this channel (worker receipts going up / child commands)
     * is tree-routed in C and never enters JS. */
    proc->ctl_route_id = qz_ctl_local_id(rt);

    qz_proc_start_read_cb(proc, bridge_proc_msg_cb, h);
    return JS_NewInt32(ctx, h->id);
}

/* pal.processPost(handle, bytes[, kind[, corr]]) → bool (I6 semantics: false =
 * write failed / peer dead). kind defaults to MESSAGE; PORT_TRANSFER makes the
 * envelope carry kind=1 (M-P3); corr = STORAGE relay correlation id (the owner's
 * reply echoes the request's corr, default 0). */
static JSValue js_pal_process_post(JSContext *ctx, JSValueConst this_val,
                                   int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt || argc < 2) return JS_NewBool(ctx, 0);
    int32_t hid = 0;
    if (JS_ToInt32(ctx, &hid, argv[0]) != 0) return JS_NewBool(ctx, 0);
    qz_proc_handle_t *h = bridge_proc_handle_get(rt, hid);
    if (!h || !h->proc) return JS_NewBool(ctx, 0);

    size_t len = 0;
    const uint8_t *data = JS_GetUint8Array(ctx, &len, argv[1]);
    if (!data) data = JS_GetArrayBuffer(ctx, &len, argv[1]);
    if (!data) return JS_ThrowTypeError(ctx, "processPost: expected bytes");

    int32_t corr = 0;
    if (argc > 3 && !JS_IsUndefined(argv[3]))
        JS_ToInt32(ctx, &corr, argv[3]);
    int rc = qz_proc_post(h->proc, 0, h->proc->id,
                            bridge_kind_arg(ctx, argc, argv, 2),
                            corr,
                            data, (uint32_t)len);
    return JS_NewBool(ctx, rc == 0);
}

/* pal.processOnMessage(handle, callback) → void (callback(Uint8Array, kind)
 * receives messages; callback(null, kind) means peer-death/EOF). Re-registering
 * replaces the old callback. */
static JSValue js_pal_process_on_message(JSContext *ctx, JSValueConst this_val,
                                         int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt || argc < 2) return JS_UNDEFINED;
    int32_t hid = 0;
    if (JS_ToInt32(ctx, &hid, argv[0]) != 0) return JS_UNDEFINED;
    qz_proc_handle_t *h = bridge_proc_handle_get(rt, hid);
    if (!h) return JS_UNDEFINED;
    if (!JS_IsFunction(ctx, argv[1]))
        return JS_ThrowTypeError(ctx,
            "processOnMessage: callback must be a function");
    JSValue old = h->onmsg;
    h->onmsg = JS_DupValue(ctx, argv[1]);
    JS_FreeValue(ctx, old);
    return JS_UNDEFINED;
}

/* pal.processTerminate(handle) → void (3-tier terminate + release the handle, idempotent) */
static JSValue js_pal_process_terminate(JSContext *ctx, JSValueConst this_val,
                                        int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt || argc < 1) return JS_UNDEFINED;
    int32_t hid = 0;
    if (JS_ToInt32(ctx, &hid, argv[0]) != 0) return JS_UNDEFINED;
    qz_proc_handle_t *h = bridge_proc_handle_get(rt, hid);
    if (!h) return JS_UNDEFINED;
    if (h->proc) {
        qz_proc_terminate(h->proc, 0);
        qz_proc_free(h->proc);
        h->proc = NULL;
    }
    JS_FreeValue(ctx, h->onmsg);
    h->onmsg = JS_UNDEFINED;
    h->ctx = NULL;
    h->live = 0;
    return JS_UNDEFINED;
}

/* pal.processPing(handle, timeoutMs) → int (liveness: detects a blocked sub
 * worker event loop. Triggered only by explicit calls, no background heartbeat.
 * Mirrors qz_ping in rt_host.c: send CONTROL{"qzjs":1,"ping":seq} (corr=seq) →
 * block waiting for the PONG the sub worker's read callback replies directly at
 * the C layer → 0=responsive / 1=timeout (peer loop blocked) / -1=channel dead
 * (EOF/state error).
 * Single flight: at most one ping per handle in flight from synchronous JS calls. */
static JSValue js_pal_process_ping(JSContext *ctx, JSValueConst this_val,
                                   int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt || argc < 1) return JS_NewInt32(ctx, -1);
    int32_t hid = 0;
    if (JS_ToInt32(ctx, &hid, argv[0]) != 0) return JS_NewInt32(ctx, -1);
    int32_t timeout_ms = 1000;
    if (argc >= 2 && JS_ToInt32(ctx, &timeout_ms, argv[1]) != 0)
        return JS_NewInt32(ctx, -1);
    qz_proc_handle_t *h = bridge_proc_handle_get(rt, hid);
    if (!h || !h->proc) return JS_NewInt32(ctx, -1);
    return JS_NewInt32(ctx, qz_proc_ping(h->proc, timeout_ms));
}
#endif /* !QZ_USE_MOCK_LIBUV */

/* pal.workerBackend → 'thread' | 'process' (the current worker backend, queried
 * by the JS layer).
 * Mock builds (QZ_USE_MOCK_LIBUV) have no ipc_process.c → always 'thread': the JS
 * layer then takes the pal.spawnWorker (thread) path; if the host still sets
 * PROCESS under mock, spawnWorker still reports NOT_SUPPORTED (worker.c I4),
 * consistent with today, no silent degradation. */
static JSValue js_pal_worker_backend(JSContext *ctx, JSValueConst this_val,
                                     int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
#ifdef QZ_USE_MOCK_LIBUV
    QZ_UNUSED(rt);
    return JS_NewString(ctx, "thread");
#else
    if (rt && rt->config.worker_backend == QZ_WORKER_BACKEND_PROCESS)
        return JS_NewString(ctx, "process");
    return JS_NewString(ctx, "thread");
#endif
}

/* Worker-side pal.postMessage(bytes[, kind]): clone bytes → the parent's inbound
 * queue (source=worker id). kind defaults to MESSAGE; PORT_TRANSFER (M-P3) makes
 * the envelope carry kind=1 in the process backend and becomes msgq flags in the
 * thread backend (the application dispatch path is unchanged). */
static JSValue js_pal_worker_emit(JSContext *ctx, JSValueConst this_val,
                                  int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) return JS_EXCEPTION;
    if (argc < 1) return JS_EXCEPTION;
    size_t len = 0;
    const uint8_t *bytes = JS_GetUint8Array(ctx, &len, argv[0]);
    if (!bytes) bytes = JS_GetArrayBuffer(ctx, &len, argv[0]);
    if (!bytes) return JS_ThrowTypeError(ctx, "worker postMessage: expected bytes");

    qz_worker_t *w = (qz_worker_t *)rt->worker_self;
    int kind = bridge_kind_arg(ctx, argc, argv, 1);
    /* I6: propagate the write result to JS instead of swallowing it. The
     * child's emit fd is non-blocking (uv_pipe_open set it), so under parent
     * backpressure the frame write can fail (EAGAIN) rather than block the
     * worker's JS thread; the thread backend likewise only drops on msgq OOM.
     * Returning the boolean lets the caller detect a dropped postMessage —
     * the old code discarded both return values, hiding real message loss. */
    int rc = -1;
    /* Thread backend: push to parent's msgq (source = worker id).
     * Process backend: parent is NULL, send via IPC child channel. */
    if (w->parent) {
        rc = qz_msg_push(w->parent, (const char *)bytes, len, w->id,
                           kind == IPC_ENV_KIND_PORT_TRANSFER
                               ? QZ_MSG_FLAG_PORT_TRANSFER : 0);
        /* Wakeup decoupled from the container (M-P7): inbound call sites wake the
         * parent qzjs thread explicitly. */
        if (rc == 0) uv_async_send(&w->parent->wake);
    }
#ifndef QZ_USE_MOCK_LIBUV
    else if (qz_ipc_child_channel() >= 0) {
        rc = qz_ipc_child_emit((int32_t)w->id, 0, (int8_t)kind,
                                 0,
                                 bytes, (uint32_t)len);
    }
#endif
    return JS_NewBool(ctx, rc == 0);
}

/* Worker-side pal.workerClose: request termination of self (does not join; the
 * parent joins at teardown) */
static JSValue js_pal_worker_close(JSContext *ctx, JSValueConst this_val,
                                   int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) return JS_EXCEPTION;
    qz_worker_t *w = (qz_worker_t *)rt->worker_self;
    /* Thread backend: terminate via parent. Process backend: parent is NULL,
     * set shutting_down + wake the loop to exit (rt_main.c checks it). */
    if (w && w->parent) {
        qz_worker_terminate(w->parent, w);
    } else if (rt) {
#ifndef QZ_USE_MOCK_LIBUV
        /* M-P4 §9.3: the process backend first sends CONTROL{closing} to tell the
         * parent "voluntary exit" -- after receiving it, the parent no longer treats
         * the following fd EOF as a crash and fires Worker.onerror. */
            qz_ipc_child_emit((int32_t)(w ? w->id : 0), 0,
                                IPC_ENV_KIND_CONTROL,
                                0,
                                (const uint8_t *)QZ_IPC_CTL_CLOSING,
                                (uint32_t)strlen(QZ_IPC_CTL_CLOSING));
#endif
        __atomic_store_n(&rt->shutting_down, 1, __ATOMIC_RELEASE);
        uv_async_send(&rt->wake);
    }
    return JS_UNDEFINED;
}

#ifndef QZ_USE_MOCK_LIBUV
/* pal.storageSync(bytes) → Uint8Array (the worker half of the M-P4 §10.2
 * single-owner proxy).
 * bytes = structured clone{op,key,value?,storageDomain} request; blocks
 * synchronously waiting for the result bytes after the main RT owner executes it
 * (C-level child_storage_sync: poll/recv wait, dispatching no JS meanwhile -- the
 * synchronous API semantics hold; parent death → EOF → throw, and the worker
 * follows the §9.4 orphan self-termination chain). Reachable only from a worker
 * process; owner/host calls error (storage executes exclusively in the main RT,
 * there is no proxy scenario). */
static JSValue js_pal_storage_sync(JSContext *ctx, JSValueConst this_val,
                                   int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) return JS_EXCEPTION;
    if (!rt->worker_self)
        return JS_ThrowInternalError(ctx,
            "storageSync: owner runtime executes storage directly");
    if (argc < 1) return JS_EXCEPTION;
    size_t len = 0;
    const uint8_t *bytes = JS_GetUint8Array(ctx, &len, argv[0]);
    if (!bytes) bytes = JS_GetArrayBuffer(ctx, &len, argv[0]);
    if (!bytes) return JS_ThrowTypeError(ctx, "storageSync: expected bytes");

    uint8_t *reply = NULL;
    uint32_t reply_len = 0;
    if (qz_ipc_child_storage_sync(rt, bytes, (uint32_t)len,
                                    &reply, &reply_len) != 0)
        return JS_ThrowInternalError(ctx,
            "storageSync: owner unreachable (runtime terminated)");
    JSValue ret = JS_NewArrayBufferCopy(ctx, reply, reply_len);
    free(reply);
    return ret;
}

/* pal.storageRelay(bytes, childId, corr) → bool (N-P4: the upstream half of a
 * non-root runtime's storage relay). Called by a worker when it receives a
 * kind=STORAGE request from its subtree: forwards the request verbatim to the
 * parent (hop by hop until the root/owner) and records "upstream corr →
 * originating child slot + downstream corr (= the corr carried by the child's
 * frame, echoed verbatim in the reply)". When the owner's reply comes back along
 * the parent channel, process_rx matches it by corr and delivers it down (the
 * rt->storage_relays table). corr is allocated monotonically from this node's
 * storage_corr_seq (shared with its own sync RPC so numbers never collide). Table
 * full → returns false (§10.2 single-flight fallback: new requests are not queued
 * when concurrent subtree requests exceed the slot count). */
static JSValue js_pal_storage_relay(JSContext *ctx, JSValueConst this_val,
                                    int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) return JS_EXCEPTION;
    if (!rt->worker_self)
        return JS_ThrowInternalError(ctx,
            "storageRelay: root runtime is the storage owner");
    if (argc < 2) return JS_EXCEPTION;
    size_t len = 0;
    const uint8_t *bytes = JS_GetUint8Array(ctx, &len, argv[0]);
    if (!bytes) bytes = JS_GetArrayBuffer(ctx, &len, argv[0]);
    if (!bytes) return JS_ThrowTypeError(ctx, "storageRelay: expected bytes");
    int32_t child = 0;
    if (JS_ToInt32(ctx, &child, argv[1]) != 0) return JS_EXCEPTION;
    int32_t down_corr = 0;
    if (argc > 2 && !JS_IsUndefined(argv[2]))
        JS_ToInt32(ctx, &down_corr, argv[2]);

    int slot = -1;
    for (int i = 0; i < QZ_MAX_PROC_HANDLES; i++) {
        if (rt->storage_relays[i].up_corr == 0) { slot = i; break; }
    }
    if (slot < 0)
        return JS_FALSE;    /* table full: concurrent subtree requests exceed the slot count, not queued (§10.2) */
    int32_t up_corr;
    do { up_corr = ++rt->storage_corr_seq; } while (up_corr == 0);
    rt->storage_relays[slot].up_corr = up_corr;
    rt->storage_relays[slot].down_corr = down_corr;
    rt->storage_relays[slot].child = child;
    if (qz_ipc_child_emit((int32_t)((qz_worker_t *)rt->worker_self)->id,
                            QZ_IPC_HOST_ID, IPC_ENV_KIND_STORAGE,
                            up_corr,
                            bytes, (uint32_t)len) != 0) {
        rt->storage_relays[slot].up_corr = 0;
        return JS_FALSE;
    }
    return JS_TRUE;
}
#endif /* !QZ_USE_MOCK_LIBUV */

/* Worker-side pal.workerId: returns its own worker id (>0). When a worker
 * transfers a MessagePort to the parent thread, the parent needs the real
 * workerId to route messages back to the peer port left in the worker via
 * pal.workerPost -- so it must be exposed here, 'parent' cannot stand in. */
static JSValue js_pal_worker_id(JSContext *ctx, JSValueConst this_val,
                                int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) return JS_EXCEPTION;
    qz_worker_t *w = (qz_worker_t *)rt->worker_self;
    if (!w) return JS_NewInt32(ctx, 0);
    return JS_NewInt32(ctx, w->id);
}

/* ================================================================
 * Multi-context JS API (Task 5) -- runs on the parent runtime, the host only
 * sees the main context.
 * spawn/suspend/resume/destroy are all driven by qzContext (context.js) through here;
 * C only does boundary conversion + calls context.c helpers; serialization
 * logic lives on the JS side.
 * ================================================================ */

/* pal.selfPath() → int[] (this runtime's §8.2 path chain).
 * Root runtime (main RT/host) = []; child = parent path ++ [this node's slot id].
 * Under ISOLATED a worker's full path comes in via spawn argv --path (rt_main.c
 * writes rt->self_path); a THREAD worker has no argv path → degrades to the
 * single element [workerId] (the THREAD tree is always depth 1, semantics equal
 * to flat). */
static JSValue js_pal_self_path(JSContext *ctx, JSValueConst this_val,
                                int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val); QZ_UNUSED(argc); QZ_UNUSED(argv);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) return JS_EXCEPTION;
    JSValue arr = JS_NewArray(ctx);
    uint32_t n = 0;
    for (uint32_t i = 0; i < rt->self_path_len; i++)
        JS_SetPropertyUint32(ctx, arr, n++, JS_NewInt32(ctx, rt->self_path[i]));
    if (n == 0 && rt->worker_self) {
        qz_worker_t *w = (qz_worker_t *)rt->worker_self;
        JS_SetPropertyUint32(ctx, arr, n++, JS_NewInt32(ctx, w->id));
    }
    return arr;
}

/* pal.contextSpawn(initScript): new child context, returns the ctx id */
static JSValue js_pal_context_spawn(JSContext *ctx, JSValueConst this_val,
                                    int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) return JS_EXCEPTION;
    if (argc < 1) return JS_EXCEPTION;
    const char *script = JS_ToCString(ctx, argv[0]);
    if (!script) return JS_EXCEPTION;
    int id = qz_ctx_spawn(rt, script);
    JS_FreeCString(ctx, script);
    if (id < 0) return JS_ThrowTypeError(ctx, "contextSpawn failed (err %d)", id);
    return JS_NewInt32(ctx, id);
}

/* pal.contextSuspend(ctxId, statePath): suspend = serialize the global clone bytes to
 * disk + destroy the ctx */
static JSValue js_pal_context_suspend(JSContext *ctx, JSValueConst this_val,
                                      int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) return JS_EXCEPTION;
    if (argc < 2) return JS_EXCEPTION;
    int32_t id;
    if (JS_ToInt32(ctx, &id, argv[0]) != 0) return JS_EXCEPTION;
    const char *path = JS_ToCString(ctx, argv[1]);
    if (!path) return JS_EXCEPTION;
    int rc = qz_ctx_serialize(rt, id, path);
    JS_FreeCString(ctx, path);
    if (rc != QZ_OK) return JS_ThrowTypeError(ctx, "contextSuspend failed (err %d)", rc);
    return JS_UNDEFINED;
}

/* pal.contextResume(ctxId, scriptRef, statePath): rebuild the ctx in its original
 * slot + restore state */
static JSValue js_pal_context_resume(JSContext *ctx, JSValueConst this_val,
                                     int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) return JS_EXCEPTION;
    if (argc < 3) return JS_EXCEPTION;
    int32_t id;
    if (JS_ToInt32(ctx, &id, argv[0]) != 0) return JS_EXCEPTION;
    const char *script = JS_ToCString(ctx, argv[1]);
    if (!script) return JS_EXCEPTION;
    const char *path = JS_ToCString(ctx, argv[2]);
    if (!path) { JS_FreeCString(ctx, script); return JS_EXCEPTION; }
    int rc = qz_ctx_rebuild(rt, id, script, path);
    JS_FreeCString(ctx, script);
    JS_FreeCString(ctx, path);
    if (rc < 0) return JS_ThrowTypeError(ctx, "contextResume failed (err %d)", rc);
    return JS_NewInt32(ctx, rc);
}

/* pal.contextDestroy(ctxId): destroy a child context (BUSY if it is active) */
static JSValue js_pal_context_destroy(JSContext *ctx, JSValueConst this_val,
                                      int argc, JSValueConst *argv)
{
    QZ_UNUSED(this_val);
    qz_t *rt = qz_get_rt_from_ctx(ctx);
    if (!rt) return JS_EXCEPTION;
    if (argc < 1) return JS_EXCEPTION;
    int32_t id;
    if (JS_ToInt32(ctx, &id, argv[0]) != 0) return JS_EXCEPTION;
    int rc = qz_ctx_destroy_id(rt, id);
    if (rc != QZ_OK) return JS_ThrowTypeError(ctx, "contextDestroy failed (err %d)", rc);
    return JS_UNDEFINED;
}

/* Trusted host -> runtime configuration channel. Messages of the form
 * {"qzjs":1,"config":{"hardwareConcurrency":N}} are consumed in C before any
 * user onmessage handler; user JS never sees the reserved message. */
static bool qz_apply_host_config(qz_t *rt, JSContext *ctx, JSValueConst data)
{
    if (!JS_IsObject(data)) return false;
    JSValue qz = JS_GetPropertyStr(ctx, data, "qzjs");
    int32_t flag = 0;
    int is = JS_IsNumber(qz) && JS_ToInt32(ctx, &flag, qz) == 0 && flag == 1;
    JS_FreeValue(ctx, qz);
    if (!is) return false;
    JSValue cfg = JS_GetPropertyStr(ctx, data, "config");
    if (!JS_IsObject(cfg)) {
        JS_FreeValue(ctx, cfg);
        return false;
    }
    unsigned hc = rt->hardware_concurrency;
    JSValue hcv = JS_GetPropertyStr(ctx, cfg, "hardwareConcurrency");
    if (JS_IsNumber(hcv)) {
        int32_t n = 0;
        if (JS_ToInt32(ctx, &n, hcv) == 0 && n > 0) {
            hc = (unsigned)n;
            rt->hardware_concurrency = hc;
            JSValue g = JS_GetGlobalObject(ctx);
            JSValue nav = JS_GetPropertyStr(ctx, g, "navigator");
            if (JS_IsObject(nav)) {
                JS_DefinePropertyValueStr(ctx, nav, "hardwareConcurrency",
                                          JS_NewInt64(ctx, (int64_t)hc),
                                          JS_PROP_CONFIGURABLE);
            }
            JS_FreeValue(ctx, nav);
            JS_FreeValue(ctx, g);
        }
    }
    JS_FreeValue(ctx, hcv);
    JS_FreeValue(ctx, cfg);
    char reply[128];
    int n = snprintf(reply, sizeof reply,
                     "{\"qzjs\":1,\"config\":{\"ok\":true,\"hardwareConcurrency\":%u}}",
                     hc);
    if (n > 0) qz_post_to_host_ex(rt, reply, (size_t)n,
                                  QZ_MESSAGE_SOURCE_RUNTIME, QZ_MESSAGE_CONTEXT_MAIN, 0);
    return true;
}

/* Main context inbound dispatch: host JSON is already parsed into a value;
 * source 0 = host. */
void qz_dispatch_message(qz_t *rt, qz_msg_t *m)
{
    /* Find __qz_dispatch__ on the main context (the first context) and call it */
    qz_ctx_t *cctx = rt->contexts[0];
    if (!cctx || !cctx->jsctx) return;
    JSContext *ctx = cctx->jsctx;
    JSValue fn = qz_ctx_get_internal_fn(ctx, "__qz_dispatch__");
    if (JS_IsFunction(ctx, fn)) {
        JSValue src = JS_NewInt32(ctx, m->source);
        JSValue data;
        /* Non-host source = cloned bytes from a process/thread worker; kind is
         * projected from the msgq flags (so PORT_TRANSFER port frames take the
         * endpoint routing). Host source is JSON text, always MESSAGE. */
        JSValue kind = JS_NewInt32(ctx, m->source == QZ_MSG_SRC_HOST
                                        ? 0 : qz_msg_kind(m->flags));
        if (m->source == QZ_MSG_SRC_HOST) {
            /* msgq guarantees m->data ends with '\0' (data[len]=='\0'), so it can
             * be fed directly to JS_ParseJSON (quickjs-ng has no JS_JSONParse). */
            data = JS_ParseJSON(ctx, m->data, m->len, "<qzjs-msg>");
            if (JS_IsException(data)) {
                /* spec §5: bad JSON → error envelope */
                JS_FreeValue(ctx, data);
                JS_FreeValue(ctx, kind);
                JS_FreeValue(ctx, fn);
                static const char *bad = "{\"type\":\"error\",\"error\":\"bad-json\"}";
                qz_post_to_host_ex(rt, bad, strlen(bad),
                                   QZ_MESSAGE_SOURCE_RUNTIME, QZ_MESSAGE_CONTEXT_MAIN, 0);
                return;
            }
            if (qz_apply_host_config(rt, ctx, data)) {
                JS_FreeValue(ctx, data);
                JS_FreeValue(ctx, src);
                JS_FreeValue(ctx, kind);
                JS_FreeValue(ctx, fn);
                return;
            }
        } else {
            data = JS_NewArrayBufferCopy(ctx, (const uint8_t *)m->data, m->len);
        }
        JSValue args[3] = { data, src, kind };
        JSValue ret = JS_Call(ctx, fn, JS_UNDEFINED, 3, args);
        if (JS_IsException(ret)) {
            /* spec §5: __qz_dispatch__ throws → error envelope. Previously
             * qz_js_call_cleanup swallowed it silently (JS_GetException + free)
             * and the host only saw a timeout. OOM is uncatchable
             * (is_uncatchable_error, same class as stack overflow):
             * JS_GetException returns an InternalError object or JS_NULL (the
             * engine's OOM-of-OOM fallback, quickjs.c:8716-8717 "throw JS_NULL to
             * avoid recursing"). The heap is still at its limit then, so building
             * the envelope object would OOM again → fall back to a static OOM
             * frame. */
            JSValue exc = JS_GetException(ctx);
            /* An Error's message/stack are non-enumerable, so JSON.stringify(err)
             * → "{}" -- take a string via toString() first, then put it in
             * detail. */
            size_t msglen = 0;
            const char *msg = (!JS_IsNull(exc) && !JS_IsException(exc))
                ? JS_ToCStringLen(ctx, &msglen, exc) : NULL;
            JS_FreeValue(ctx, exc);
            JSValue env = JS_NewObject(ctx);
            bool posted = false;
            if (!JS_IsException(env)) {
                JS_SetPropertyStr(ctx, env, "type",
                                  JS_NewString(ctx, "error"));
                JS_SetPropertyStr(ctx, env, "error",
                                  JS_NewString(ctx, "dispatch-failed"));
                if (msg)
                    JS_SetPropertyStr(ctx, env, "detail",
                                      JS_NewStringLen(ctx, msg, msglen));
                else
                    JS_SetPropertyStr(ctx, env, "detail",
                                      JS_NewString(ctx, "out-of-memory"));
                JSValue j = JS_JSONStringify(ctx, env, JS_UNDEFINED,
                                             JS_UNDEFINED);
                if (!JS_IsException(j)) {
                    size_t slen;
                    const char *s = JS_ToCStringLen(ctx, &slen, j);
                    if (s) {
                        qz_post_to_host_ex(rt, s, slen,
                                           QZ_MESSAGE_SOURCE_CRASH, QZ_MESSAGE_CONTEXT_MAIN, 0);
                        JS_FreeCString(ctx, s);
                        posted = true;
                    }
                }
                JS_FreeValue(ctx, j);
                JS_FreeValue(ctx, env);
            }
            JS_FreeCString(ctx, msg);
            if (!posted) {
                /* Double OOM (the envelope object cannot be built) or stringify failed */
                static const char *oom =
                    "{\"type\":\"error\",\"error\":\"out-of-memory\"}";
                qz_post_to_host_ex(rt, oom, strlen(oom),
                                   QZ_MESSAGE_SOURCE_CRASH, QZ_MESSAGE_CONTEXT_MAIN, 0);
            }
        }
        JS_FreeValue(ctx, ret);
        JS_FreeValue(ctx, data);
        JS_FreeValue(ctx, src);
        JS_FreeValue(ctx, kind);
    }
    JS_FreeValue(ctx, fn);
}

/* ================================================================
 * Create the internal pal JS object (per-context version)
 * ================================================================ */



JSValue qz_create_pal_object_ctx(qz_t *rt, qz_ctx_t *ctx)
{
    JSContext *jsctx = ctx->jsctx;
    JSValue pal = JS_NewObject(jsctx);
    if (JS_IsException(pal)) {
        return JS_EXCEPTION;
    }

    /* Sync functions */
    JS_SetPropertyStr(jsctx, pal, "asyncContextGet", JS_NewCFunction(jsctx, js_pal_async_context_get, "asyncContextGet", 0));
    JS_SetPropertyStr(jsctx, pal, "asyncContextSet", JS_NewCFunction(jsctx, js_pal_async_context_set, "asyncContextSet", 1));
    JS_SetPropertyStr(jsctx, pal, "timeNow", JS_NewCFunction(jsctx, js_pal_time_now, "timeNow", 0));
    JS_SetPropertyStr(jsctx, pal, "hrtime", JS_NewCFunction(jsctx, js_pal_hrtime, "hrtime", 0));
    /* Eval with a source name (for stack frames / breakpoint matching, see js_pal_native_eval_script) */
    JS_SetPropertyStr(jsctx, pal, "nativeEvalScript",
                      JS_NewCFunction(jsctx, js_pal_native_eval_script, "nativeEvalScript", 2));
    JS_SetPropertyStr(jsctx, pal, "log", JS_NewCFunction(jsctx, js_pal_log, "log", 2));
    JS_SetPropertyStr(jsctx, pal, "timerStop", JS_NewCFunction(jsctx, js_pal_timer_stop, "timerStop", 1));

    /* Timer start (returns {handle, promise}) */
    JS_SetPropertyStr(jsctx, pal, "timerStart", JS_NewCFunction(jsctx, js_pal_timer_start, "timerStart", 2));

    /* Async functions (return Promises) — stubs until Task 3 */
    JS_SetPropertyStr(jsctx, pal, "httpRequest", JS_NewCFunction(jsctx, js_pal_http_request, "httpRequest", 4));
    JS_SetPropertyStr(jsctx, pal, "httpRequestStream", JS_NewCFunction(jsctx, js_pal_http_request_stream, "httpRequestStream", 7));
    JS_SetPropertyStr(jsctx, pal, "httpRequestAbort", JS_NewCFunction(jsctx, js_pal_http_request_abort, "httpRequestAbort", 1));
    JS_SetPropertyStr(jsctx, pal, "fsRead", JS_NewCFunction(jsctx, js_pal_fs_read, "fsRead", 1));
    JS_SetPropertyStr(jsctx, pal, "fsReadBinary", JS_NewCFunction(jsctx, js_pal_fs_read_binary, "fsReadBinary", 1));
    JS_SetPropertyStr(jsctx, pal, "fsReadSync", JS_NewCFunction(jsctx, js_pal_fs_read_sync, "fsReadSync", 1));
    JS_SetPropertyStr(jsctx, pal, "fsWriteSync", JS_NewCFunction(jsctx, js_pal_fs_write_sync, "fsWriteSync", 2));
    JS_SetPropertyStr(jsctx, pal, "fsWrite", JS_NewCFunction(jsctx, js_pal_fs_write, "fsWrite", 2));
    JS_SetPropertyStr(jsctx, pal, "fsMkdir", JS_NewCFunction(jsctx, js_pal_fs_mkdir, "fsMkdir", 1));
    JS_SetPropertyStr(jsctx, pal, "fsStat", JS_NewCFunction(jsctx, js_pal_fs_stat, "fsStat", 1));
    JS_SetPropertyStr(jsctx, pal, "fsRmdir", JS_NewCFunction(jsctx, js_pal_fs_rmdir, "fsRmdir", 1));
    JS_SetPropertyStr(jsctx, pal, "fsOpenSync", JS_NewCFunction(jsctx, js_pal_fs_open_sync, "fsOpenSync", 1));
    JS_SetPropertyStr(jsctx, pal, "fsPreadSync", JS_NewCFunction(jsctx, js_pal_fs_pread_sync, "fsPreadSync", 3));
    JS_SetPropertyStr(jsctx, pal, "fsPwriteSync", JS_NewCFunction(jsctx, js_pal_fs_pwrite_sync, "fsPwriteSync", 3));
    JS_SetPropertyStr(jsctx, pal, "fsFtruncateSync", JS_NewCFunction(jsctx, js_pal_fs_ftruncate_sync, "fsFtruncateSync", 2));
    JS_SetPropertyStr(jsctx, pal, "fsFsyncSync", JS_NewCFunction(jsctx, js_pal_fs_fsync_sync, "fsFsyncSync", 1));
    JS_SetPropertyStr(jsctx, pal, "fsSizeSync", JS_NewCFunction(jsctx, js_pal_fs_size_sync, "fsSizeSync", 1));
    JS_SetPropertyStr(jsctx, pal, "fsCloseSync", JS_NewCFunction(jsctx, js_pal_fs_close_sync, "fsCloseSync", 1));
    JS_SetPropertyStr(jsctx, pal, "fsStatSync", JS_NewCFunction(jsctx, js_pal_fs_stat_sync, "fsStatSync", 2));
    JS_SetPropertyStr(jsctx, pal, "fsFstatSync", JS_NewCFunction(jsctx, js_pal_fs_fstat_sync, "fsFstatSync", 1));
    JS_SetPropertyStr(jsctx, pal, "fsExistsSync", JS_NewCFunction(jsctx, js_pal_fs_exists_sync, "fsExistsSync", 1));
    JS_SetPropertyStr(jsctx, pal, "fsMkdirSync", JS_NewCFunction(jsctx, js_pal_fs_mkdir_sync, "fsMkdirSync", 2));
    JS_SetPropertyStr(jsctx, pal, "fsReaddirSync", JS_NewCFunction(jsctx, js_pal_fs_readdir_sync, "fsReaddirSync", 1));
    JS_SetPropertyStr(jsctx, pal, "fsRemoveSync", JS_NewCFunction(jsctx, js_pal_fs_remove_sync, "fsRemoveSync", 1));
    JS_SetPropertyStr(jsctx, pal, "fsRmdirSync", JS_NewCFunction(jsctx, js_pal_fs_rmdir_sync, "fsRmdirSync", 1));
    JS_SetPropertyStr(jsctx, pal, "fsRenameSync", JS_NewCFunction(jsctx, js_pal_fs_rename_sync, "fsRenameSync", 2));
    JS_SetPropertyStr(jsctx, pal, "fsRealpathSync", JS_NewCFunction(jsctx, js_pal_fs_realpath_sync, "fsRealpathSync", 1));
    JS_SetPropertyStr(jsctx, pal, "fsReadlinkSync", JS_NewCFunction(jsctx, js_pal_fs_readlink_sync, "fsReadlinkSync", 1));
    JS_SetPropertyStr(jsctx, pal, "fsSymlinkSync", JS_NewCFunction(jsctx, js_pal_fs_symlink_sync, "fsSymlinkSync", 2));
    JS_SetPropertyStr(jsctx, pal, "fsLinkSync", JS_NewCFunction(jsctx, js_pal_fs_link_sync, "fsLinkSync", 2));
    JS_SetPropertyStr(jsctx, pal, "fsFchmodSync", JS_NewCFunction(jsctx, js_pal_fs_fchmod_sync, "fsFchmodSync", 2));
    JS_SetPropertyStr(jsctx, pal, "fsFutimesSync", JS_NewCFunction(jsctx, js_pal_fs_futimes_sync, "fsFutimesSync", 3));
    JS_SetPropertyStr(jsctx, pal, "fsLutimesSync", JS_NewCFunction(jsctx, js_pal_fs_lutimes_sync, "fsLutimesSync", 3));
    JS_SetPropertyStr(jsctx, pal, "fsChownSync", JS_NewCFunction(jsctx, js_pal_fs_chown_sync, "fsChownSync", 3));
    JS_SetPropertyStr(jsctx, pal, "fsLchownSync", JS_NewCFunction(jsctx, js_pal_fs_lchown_sync, "fsLchownSync", 3));
    JS_SetPropertyStr(jsctx, pal, "fsFchownSync", JS_NewCFunction(jsctx, js_pal_fs_fchown_sync, "fsFchownSync", 3));
    JS_SetPropertyStr(jsctx, pal, "getuid", JS_NewCFunction(jsctx, js_pal_getuid, "getuid", 0));
    JS_SetPropertyStr(jsctx, pal, "getgid", JS_NewCFunction(jsctx, js_pal_getgid, "getgid", 0));
    JS_SetPropertyStr(jsctx, pal, "getppid", JS_NewCFunction(jsctx, js_pal_getppid, "getppid", 0));
    JS_SetPropertyStr(jsctx, pal, "memoryUsage", JS_NewCFunction(jsctx, js_pal_memory_usage, "memoryUsage", 0));
    JS_SetPropertyStr(jsctx, pal, "cpuUsage", JS_NewCFunction(jsctx, js_pal_cpu_usage, "cpuUsage", 0));
    JS_SetPropertyStr(jsctx, pal, "resourceUsage", JS_NewCFunction(jsctx, js_pal_resource_usage, "resourceUsage", 0));
    JS_SetPropertyStr(jsctx, pal, "execPath", JS_NewCFunction(jsctx, js_pal_exec_path, "execPath", 0));
    JS_SetPropertyStr(jsctx, pal, "kill", JS_NewCFunction(jsctx, js_pal_kill, "kill", 2));
    JS_SetPropertyStr(jsctx, pal, "execSync", JS_NewCFunction(jsctx, js_pal_exec_sync, "execSync", 1));
    JS_SetPropertyStr(jsctx, pal, "fsStatfsSync", JS_NewCFunction(jsctx, js_pal_fs_statfs_sync, "fsStatfsSync", 1));
    JS_SetPropertyStr(jsctx, pal, "cpuCount", JS_NewCFunction(jsctx, js_pal_cpu_count, "cpuCount", 0));
    JS_SetPropertyStr(jsctx, pal, "hardwareConcurrency", JS_NewCFunction(jsctx, js_pal_hardware_concurrency, "hardwareConcurrency", 0));
    JS_SetPropertyStr(jsctx, pal, "totalmem", JS_NewCFunction(jsctx, js_pal_totalmem, "totalmem", 0));
    JS_SetPropertyStr(jsctx, pal, "freemem", JS_NewCFunction(jsctx, js_pal_freemem, "freemem", 0));
    JS_SetPropertyStr(jsctx, pal, "uptime", JS_NewCFunction(jsctx, js_pal_uptime, "uptime", 0));
    JS_SetPropertyStr(jsctx, pal, "machine", JS_NewCFunction(jsctx, js_pal_machine, "machine", 0));
    JS_SetPropertyStr(jsctx, pal, "version", JS_NewCFunction(jsctx, js_pal_version, "version", 0));
    JS_SetPropertyStr(jsctx, pal, "loadavg", JS_NewCFunction(jsctx, js_pal_loadavg, "loadavg", 0));
    JS_SetPropertyStr(jsctx, pal, "fsChmodSync", JS_NewCFunction(jsctx, js_pal_fs_chmod_sync, "fsChmodSync", 2));
    JS_SetPropertyStr(jsctx, pal, "fsUtimesSync", JS_NewCFunction(jsctx, js_pal_fs_utimes_sync, "fsUtimesSync", 3));
    JS_SetPropertyStr(jsctx, pal, "fsAccessSync", JS_NewCFunction(jsctx, js_pal_fs_access_sync, "fsAccessSync", 2));
    JS_SetPropertyStr(jsctx, pal, "fsReadFdSync", JS_NewCFunction(jsctx, js_pal_fs_read_fd_sync, "fsReadFdSync", 2));
    JS_SetPropertyStr(jsctx, pal, "fsWriteFdSync", JS_NewCFunction(jsctx, js_pal_fs_write_fd_sync, "fsWriteFdSync", 2));
    JS_SetPropertyStr(jsctx, pal, "fsExists", JS_NewCFunction(jsctx, js_pal_fs_exists, "fsExists", 1));
    JS_SetPropertyStr(jsctx, pal, "fsRemove", JS_NewCFunction(jsctx, js_pal_fs_remove, "fsRemove", 1));
    JS_SetPropertyStr(jsctx, pal, "fsList", JS_NewCFunction(jsctx, js_pal_fs_list, "fsList", 1));
    JS_SetPropertyStr(jsctx, pal, "storageGet", JS_NewCFunction(jsctx, js_pal_storage_get, "storageGet", 1));
    JS_SetPropertyStr(jsctx, pal, "storageSet", JS_NewCFunction(jsctx, js_pal_storage_set, "storageSet", 2));
    JS_SetPropertyStr(jsctx, pal, "storageDel", JS_NewCFunction(jsctx, js_pal_storage_del, "storageDel", 1));
    JS_SetPropertyStr(jsctx, pal, "localStoragePath", JS_NewCFunction(jsctx, js_pal_local_storage_path, "localStoragePath", 0));

    /* Sync CSPRNG */
    JS_SetPropertyStr(jsctx, pal, "randomBytes", JS_NewCFunction(jsctx, js_pal_random_bytes, "randomBytes", 1));
    JS_SetPropertyStr(jsctx, pal, "cwd", JS_NewCFunction(jsctx, js_pal_cwd, "cwd", 0));
    JS_SetPropertyStr(jsctx, pal, "pid", JS_NewCFunction(jsctx, js_pal_pid, "pid", 0));
    JS_SetPropertyStr(jsctx, pal, "writeStdout", JS_NewCFunction(jsctx, js_pal_write_stdout, "writeStdout", 1));
    JS_SetPropertyStr(jsctx, pal, "writeStderr", JS_NewCFunction(jsctx, js_pal_write_stderr, "writeStderr", 1));

    /* MessagePort transfer: allocate a globally unique pair of port ids (usable by worker and parent) */
    JS_SetPropertyStr(jsctx, pal, "portCreate", JS_NewCFunction(jsctx, js_pal_port_create, "portCreate", 0));

    /* Current worker backend ('thread' | 'process') -- queryable from parent and worker runtimes */
    JS_SetPropertyStr(jsctx, pal, "workerBackend", JS_NewCFunction(jsctx, js_pal_worker_backend, "workerBackend", 0));

    /* Host message boundary / Web Worker (Task 4).
     * worker runtime (rt->worker_self non-NULL): postMessage → parent inbound
     * (cloned bytes), plus workerClose; a worker has no visibility into the host
     * mailbox (qz_post_to_host drops it), but holds the process primitives to
     * support §1.1 nested spawn (new Worker inside a worker starts a child
     * process). Parent runtime: postMessage → host JSON, plus spawnWorker /
     * workerPost / workerTerminate. */
    /* §8.2 path chain (queryable from parent and worker runtimes; the endpoint identity source for the JS port layer) */
    JS_SetPropertyStr(jsctx, pal, "selfPath", JS_NewCFunction(jsctx, js_pal_self_path, "selfPath", 0));
    if (rt->worker_self) {
        JS_SetPropertyStr(jsctx, pal, "postMessage", JS_NewCFunction(jsctx, js_pal_worker_emit, "postMessage", 1));
        JS_SetPropertyStr(jsctx, pal, "workerClose", JS_NewCFunction(jsctx, js_pal_worker_close, "workerClose", 0));
        JS_SetPropertyStr(jsctx, pal, "workerId", JS_NewCFunction(jsctx, js_pal_worker_id, "workerId", 0));
#ifndef QZ_USE_MOCK_LIBUV
        /* M-P4 §10.2: synchronous storage RPC (worker process localStorage proxy →
         * main RT owner). Not registered in mock builds (no ipc_process.c) -- a
         * THREAD worker has no localStorage (baseline does not regress), and with
         * workerBackend()==='thread' setupLocalStorage returns immediately, so
         * storageSync is unreachable. */
        JS_SetPropertyStr(jsctx, pal, "storageSync", JS_NewCFunction(jsctx, js_pal_storage_sync, "storageSync", 1));
        /* N-P4: storage relay -- a non-root runtime forwards its subtree's
         * kind=STORAGE requests upward, and the owner (root)'s replies are delivered
         * down by process_rx per the registrations (§10.2 single-owner proxy,
         * nested: a grandchild's localStorage reaches the main RT owner through each
         * level). */
        JS_SetPropertyStr(jsctx, pal, "storageRelay", JS_NewCFunction(jsctx, js_pal_storage_relay, "storageRelay", 2));
        /* §1.1 nested spawn: a worker process registers the generic process
         * primitives too, so the JS Worker wrapper (worker.js) can start child
         * worker processes with new Worker inside a worker. Same signatures as the
         * parent runtime; read callbacks/slot registration reuse the existing
         * bridge implementation. */
        JS_SetPropertyStr(jsctx, pal, "processSpawn", JS_NewCFunction(jsctx, js_pal_process_spawn, "processSpawn", 3));
        JS_SetPropertyStr(jsctx, pal, "processPost", JS_NewCFunction(jsctx, js_pal_process_post, "processPost", 2));
        JS_SetPropertyStr(jsctx, pal, "processOnMessage", JS_NewCFunction(jsctx, js_pal_process_on_message, "processOnMessage", 2));
        JS_SetPropertyStr(jsctx, pal, "processTerminate", JS_NewCFunction(jsctx, js_pal_process_terminate, "processTerminate", 1));
        JS_SetPropertyStr(jsctx, pal, "processPing", JS_NewCFunction(jsctx, js_pal_process_ping, "processPing", 2));
#endif
    } else {
        JS_SetPropertyStr(jsctx, pal, "postMessage", JS_NewCFunction(jsctx, js_pal_post_message, "postMessage", 1));
        JS_SetPropertyStr(jsctx, pal, "spawnWorker", JS_NewCFunction(jsctx, js_pal_spawn_worker, "spawnWorker", 1));
        JS_SetPropertyStr(jsctx, pal, "workerPost", JS_NewCFunction(jsctx, js_pal_worker_post, "workerPost", 2));
        JS_SetPropertyStr(jsctx, pal, "workerTerminate", JS_NewCFunction(jsctx, js_pal_worker_terminate, "workerTerminate", 1));
#ifndef QZ_USE_MOCK_LIBUV
        /* Generic process primitives (spawn layering, Phase B) -- used by the JS Worker wrapper */
        JS_SetPropertyStr(jsctx, pal, "processSpawn", JS_NewCFunction(jsctx, js_pal_process_spawn, "processSpawn", 3));
        JS_SetPropertyStr(jsctx, pal, "processPost", JS_NewCFunction(jsctx, js_pal_process_post, "processPost", 2));
        JS_SetPropertyStr(jsctx, pal, "processOnMessage", JS_NewCFunction(jsctx, js_pal_process_on_message, "processOnMessage", 2));
        JS_SetPropertyStr(jsctx, pal, "processTerminate", JS_NewCFunction(jsctx, js_pal_process_terminate, "processTerminate", 1));
        JS_SetPropertyStr(jsctx, pal, "processPing", JS_NewCFunction(jsctx, js_pal_process_ping, "processPing", 2));
#endif
        /* Multi-context (Task 5) -- parent runtime only */
        JS_SetPropertyStr(jsctx, pal, "contextSpawn", JS_NewCFunction(jsctx, js_pal_context_spawn, "contextSpawn", 1));
        JS_SetPropertyStr(jsctx, pal, "contextSuspend", JS_NewCFunction(jsctx, js_pal_context_suspend, "contextSuspend", 2));
        JS_SetPropertyStr(jsctx, pal, "contextResume", JS_NewCFunction(jsctx, js_pal_context_resume, "contextResume", 3));
        JS_SetPropertyStr(jsctx, pal, "contextDestroy", JS_NewCFunction(jsctx, js_pal_context_destroy, "contextDestroy", 1));
#ifndef QZ_USE_MOCK_LIBUV
        /* TCP socket PAL — excluded from mock-libuv test builds */
        qz_tcp_io_init(jsctx, pal);
#endif
    }

    return pal;
}
