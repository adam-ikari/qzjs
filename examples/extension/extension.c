/*
 * qzjs — extension: a C extension registering a native function as a JS global
 *
 * Extension mechanism: at compile time a custom qz_ext_t is added to the
 * QZ_EXTENSIONS table; its init hook runs when the context is created and can
 * register globals with the QuickJS API (qz_get_active_jsctx is an internal
 * helper declared in src/base/qz_rt.h, available only to extensions compiled
 * into qzjs).
 *
 * Build (the extension must be compiled into the qzjs library, not a
 * standalone executable; run from the repository root):
 *   cmake -B build_ext -DCMAKE_BUILD_TYPE=Release \
 *         -DQZ_EXTRA_SOURCES="$(pwd)/examples/extension/extension.c" \
 *         -DQZ_EXTRA_HEADERS="$(pwd)/examples/extension/greet_ext.h" \
 *         -DQZ_EXTENSIONS="QZ_DEFAULT_EXTENSIONS &greet_ext"
 *   cmake --build build_ext --parallel
 * Run (-e discards the expression value, so call console.log yourself):
 *   ./build_ext/qzjs -e 'console.log(greet("qzjs"), greet(42))'
 *   # → Hello, qzjs! Hello, 42!
 */
#include <qzjs/qzjs.h>
#include <quickjs.h>
#include "../../src/base/qz_rt.h"

/* Native function: greet(name) → returns a string */
static JSValue js_greet(JSContext *ctx, JSValueConst this_val,
                        int argc, JSValueConst *argv) {
    (void)this_val;
    const char *name = argc > 0 ? JS_ToCString(ctx, argv[0]) : "world";
    char buf[128];
    snprintf(buf, sizeof buf, "Hello, %s!", name ? name : "?");
    if (name) JS_FreeCString(ctx, name);
    return JS_NewString(ctx, buf);
}

/* Extension init: attach greet as a global on the active context */
static int greet_init(qz_ext_t *ext, qz_t *rt) {
    (void)ext;
    JSContext *ctx = qz_get_active_jsctx(rt);
    if (!ctx) return -1;
    JSValue global = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, global, "greet",
                      JS_NewCFunction(ctx, js_greet, "greet", 1));
    JS_FreeValue(ctx, global);
    return 0;
}

qz_ext_t greet_ext = {
    .name   = "greet",
    .init   = greet_init,
    .destroy = NULL,
    .suspend = NULL,
    .resume  = NULL,
};
