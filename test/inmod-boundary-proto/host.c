/* in-module cross-boundary ABI prototype host driver (see IN_MODULE_DESIGN.md section 10)
 *
 * Uses the vendored WAMR (libiwasm.a) to load guest.wasm and register qz_host.* natives,
 * verifying:
 *   (1) the guest calls the host through imports (greet -> qz_host.log)
 *   (2) reflow shape: pull_now -> qz_host.now -> write back to memory -> host reads it back
 *
 * The section 10.4 "import pull" model: the host holds no JSValue, it moves bytes only. No JS in this prototype.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include "wasm_export.h"

/* ---- host capability implementations (section 10.3 primitives) ---- */

/* qz_host.log(level, ptr, len) - read bytes from wasm memory, never touch JSValue */
static void host_log(wasm_exec_env_t exec_env, int32_t level, int32_t ptr, int32_t len)
{
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(exec_env);
    const char *src = (const char *)wasm_runtime_addr_app_to_native(inst, (uint64_t)ptr);
    if (!src || len < 0) return;
    FILE *out = (level >= 1) ? stderr : stdout;
    fprintf(out, "[qz_host.log] ");
    fwrite(src, 1, (size_t)len, out);
    fflush(out);
}

/* qz_host.now() -> i64 - host clock (mimics uv_now / uv_hrtime) */
static int64_t host_now(wasm_exec_env_t exec_env)
{
    (void)exec_env;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* registry: logical name -> implementation + WAMR signature string */
static NativeSymbol qz_host_natives[] = {
    { "log", (void *)host_log, "(iii)", NULL },
    { "now", (void *)host_now, "()I",   NULL },  /* I = i64 */
};

int main(int argc, char **argv)
{
    const char *wasm_path = (argc > 1) ? argv[1] : "guest.wasm";
    char err[256];

    /* read the wasm file */
    FILE *f = fopen(wasm_path, "rb");
    if (!f) { fprintf(stderr, "open %s: %m\n", wasm_path); return 1; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc((size_t)n);
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) { fprintf(stderr, "read failed\n"); return 1; }
    fclose(f);

    /* init WAMR + register natives (section 10.3: import module name "qz_host") */
    RuntimeInitArgs init;
    memset(&init, 0, sizeof(init));
    init.mem_alloc_type = Alloc_With_System_Allocator;
    if (!wasm_runtime_full_init(&init)) {
        fprintf(stderr, "wasm_runtime_full_init failed\n");
        return 1;
    }
    if (!wasm_runtime_register_natives("qz_host", qz_host_natives,
                                       sizeof(qz_host_natives) / sizeof(qz_host_natives[0]))) {
        fprintf(stderr, "register_natives qz_host failed: %s\n", err);
        return 1;
    }

    /* load + instantiate */
    wasm_module_t module = wasm_runtime_load(buf, (uint32_t)n, err, sizeof(err));
    if (!module) { fprintf(stderr, "load failed: %s\n", err); return 1; }
    wasm_module_inst_t inst = wasm_runtime_instantiate(module, 8192, 8192, err, sizeof(err));
    if (!inst) { fprintf(stderr, "instantiate failed: %s\n", err); return 1; }
    wasm_exec_env_t env = wasm_runtime_create_exec_env(inst, 8192);
    if (!env) { fprintf(stderr, "create_exec_env failed\n"); return 1; }

    /* ---- check 1: synchronous cross-boundary call to host log ---- */
    printf("=== check 1: guest -> qz_host.log ===\n");
    wasm_function_inst_t greet = wasm_runtime_lookup_function(inst, "greet");
    if (!greet) { fprintf(stderr, "lookup greet failed\n"); return 1; }
    if (!wasm_runtime_call_wasm(env, greet, 0, NULL)) {
        fprintf(stderr, "call greet failed: %s\n", wasm_runtime_get_exception(inst));
        return 1;
    }
    printf("  -> greet call succeeded (stderr above should show 'hello from wasm guest')\n");

    /* ---- check 2: reflow shape (host value -> wasm memory -> host reads back) ---- */
    printf("=== check 2: guest calls qz_host.now and writes back to memory ===\n");
    wasm_function_inst_t pull = wasm_runtime_lookup_function(inst, "pull_now");
    if (!pull) { fprintf(stderr, "lookup pull_now failed\n"); return 1; }
    uint32_t results[1] = {0};
    if (!wasm_runtime_call_wasm(env, pull, 0, results)) {
        fprintf(stderr, "call pull_now failed: %s\n", wasm_runtime_get_exception(inst));
        return 1;
    }
    int32_t buf_ptr = (int32_t)results[0];
    int64_t *t = (int64_t *)wasm_runtime_addr_app_to_native(inst, (uint64_t)buf_ptr);
    printf("  -> pull_now returned buf_ptr=%d, read back i64 now=%lld\n", buf_ptr, (long long)*t);
    printf("  -> host side read the value from wasm memory (no JSValue, pure bytes)\n");

    printf("\nOK: both cross-boundary ABI prototype paths work\n");

    wasm_runtime_destroy_exec_env(env);
    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
    wasm_runtime_destroy();
    free(buf);
    return 0;
}
