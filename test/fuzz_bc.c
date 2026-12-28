/* Minimal libFuzzer harness: feeds arbitrary bytes to the QuickJS bytecode
 * deserializer (JS_ReadObject + JS_READ_OBJ_BYTECODE) -- the parse qzjs
 * performs on the embedded polyfill (src/qzvm/context.c) and on worker boot
 * shims (src/host/qzjs.c). Read-only: the resulting value is freed, never
 * evaluated.
 *
 * Built and run by `make verify-fuzz`; the CI fuzz-smoke job uses the same
 * source shape inline. */
#include <stddef.h>
#include <stdint.h>
#include "quickjs.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    JSRuntime *rt = JS_NewRuntime();
    if (!rt)
        return 0;
    JSContext *ctx = JS_NewContext(rt);
    if (ctx) {
        JSValue val = JS_ReadObject(ctx, data, size, JS_READ_OBJ_BYTECODE);
        JS_FreeValue(ctx, val);
        JS_FreeContext(ctx);
    }
    JS_FreeRuntime(rt);
    return 0;
}
