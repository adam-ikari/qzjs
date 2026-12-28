/*
 * qzjs SQLite Extension
 *
 * Native SQLite (deps/sqlite3 amalgamation) exposed as a `sqlite` global:
 *
 *   const db = sqlite.open(":memory:");
 *   db.exec("create table t(x integer, s text)");
 *   db.run("insert into t values (?, ?)", [1, "a"]);
 *   db.all("select * from t");   // [{x:1, s:"a"}]
 *   db.get("select count(*) as n from t");  // {n:1}
 *   db.close();
 *
 * Compiled only with QZ_WITH_SQLITE. One sqlite3 connection per JS object;
 * the finalizer closes it if the script did not.
 */

#include "base/qz_rt.h"

#if QZ_WITH_SQLITE

#include <sqlite3.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

typedef struct {
    sqlite3 *db;
} qz_sqlite_db;

/* The class id belongs to the JSRuntime and may differ on every context init; after the
 * runtime is destroyed the address can be reused, so there is no per-runtime cache.
 * The current context's id is stored in a hidden global property; the finalizer has no
 * ctx, so it scans the ids registered over time (JS_GetOpaque only compares numbers, so
 * this is safe). */
#define QZ_SQLITE_MAX_CLASSES 128
static JSClassID g_sqlite_ids[QZ_SQLITE_MAX_CLASSES];
static int g_sqlite_id_count;

static void js_sqlite_db_finalizer(JSRuntime *rt, JSValue val)
{
    qz_sqlite_db *s = NULL;
    for (int i = 0; i < g_sqlite_id_count && !s; i++)
        s = JS_GetOpaque(val, g_sqlite_ids[i]);
    if (!s) return;
    if (s->db) sqlite3_close_v2(s->db);
    js_free_rt(rt, s);
}

static int32_t sqlite_ctx_id(JSContext *ctx)
{
    JSValue intr = qz_ctx_get_internal_obj(ctx);
    if (!JS_IsObject(intr)) { JS_FreeValue(ctx, intr); return -1; }
    JSValue idv = JS_GetPropertyStr(ctx, intr, "__qz_sqlite_id");
    JS_FreeValue(ctx, intr);
    int32_t id = -1;
    if (!JS_IsUndefined(idv)) JS_ToInt32(ctx, &id, idv);
    JS_FreeValue(ctx, idv);
    return id;
}

static qz_sqlite_db *sqlite_db_of(JSContext *ctx, JSValueConst this_val)
{
    int32_t id = sqlite_ctx_id(ctx);
    qz_sqlite_db *s = id >= 0 ? JS_GetOpaque(this_val, (JSClassID)id) : NULL;
    if (!s) JS_ThrowTypeError(ctx, "not a sqlite database");
    return s;
}

/* Uniform error shape: SqliteError (recognizable name, message carries sqlite's own text). */
static JSValue sqlite_throw(JSContext *ctx, const char *what, const char *detail)
{
    char msg[512];
    snprintf(msg, sizeof msg, "sqlite %s: %s", what, detail ? detail : "unknown error");
    JSValue err = JS_NewError(ctx);
    JS_DefinePropertyValueStr(ctx, err, "name", JS_NewString(ctx, "SqliteError"),
                              JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_DefinePropertyValueStr(ctx, err, "message", JS_NewString(ctx, msg),
                              JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    return JS_Throw(ctx, err);
}

/* Argument array → sqlite binding (number/string/boolean/null/undefined). */
static int sqlite_bind_args(JSContext *ctx, sqlite3_stmt *st, JSValueConst arr)
{
    if (JS_IsUndefined(arr) || JS_IsNull(arr)) return 0;
    JSValue lv = JS_GetPropertyStr(ctx, arr, "length");
    uint32_t n = 0;
    if (JS_ToUint32(ctx, &n, lv) != 0) { JS_FreeValue(ctx, lv); return -1; }
    JS_FreeValue(ctx, lv);
    for (uint32_t i = 0; i < n; i++) {
        JSValue v = JS_GetPropertyUint32(ctx, arr, i);
        int idx = (int)i + 1, rc = SQLITE_MISUSE;
        if (JS_IsNumber(v)) {
            double d = 0;
            JS_ToFloat64(ctx, &d, v);
            rc = sqlite3_bind_double(st, idx, d);
        } else if (JS_IsString(v)) {
            const char *str = JS_ToCString(ctx, v);
            if (str) {
                rc = sqlite3_bind_text(st, idx, str, -1, SQLITE_TRANSIENT);
                JS_FreeCString(ctx, str);
            }
        } else if (JS_IsBool(v)) {
            rc = sqlite3_bind_int(st, idx, JS_ToBool(ctx, v));
        } else if (JS_IsNull(v) || JS_IsUndefined(v)) {
            rc = sqlite3_bind_null(st, idx);
        }
        JS_FreeValue(ctx, v);
        if (rc != SQLITE_OK) return -1;
    }
    return 0;
}

/* Current row → JS object (column names as keys). */
static JSValue sqlite_row_to_js(JSContext *ctx, sqlite3_stmt *st)
{
    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj)) return obj;
    const int n = sqlite3_column_count(st);
    for (int i = 0; i < n; i++) {
        const char *name = sqlite3_column_name(st, i);
        JSValue v;
        switch (sqlite3_column_type(st, i)) {
        case SQLITE_INTEGER:
            v = JS_NewFloat64(ctx, (double)sqlite3_column_int64(st, i));
            break;
        case SQLITE_FLOAT:
            v = JS_NewFloat64(ctx, sqlite3_column_double(st, i));
            break;
        case SQLITE_TEXT:
            v = JS_NewStringLen(ctx, (const char *)sqlite3_column_text(st, i),
                                (size_t)sqlite3_column_bytes(st, i));
            break;
        case SQLITE_BLOB:
            v = JS_NewUint8ArrayCopy(ctx, (const uint8_t *)sqlite3_column_blob(st, i),
                                    (size_t)sqlite3_column_bytes(st, i));
            break;
        default:
            v = JS_NULL;
            break;
        }
        JS_SetPropertyStr(ctx, obj, name, v);
    }
    return obj;
}

static JSValue js_sqlite_open(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    const char *path = ":memory:";
    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        path = JS_ToCString(ctx, argv[0]);
        if (!path) return JS_EXCEPTION;
    }
    sqlite3 *db = NULL;
    int rc = sqlite3_open(path, &db);
    if (argc > 0 && !JS_IsUndefined(argv[0])) JS_FreeCString(ctx, path);
    if (rc != SQLITE_OK) {
        JSValue err = sqlite_throw(ctx, "open", db ? sqlite3_errmsg(db) : NULL);
        if (db) sqlite3_close(db);
        return err;
    }
    qz_sqlite_db *s = js_mallocz(ctx, sizeof *s);
    if (!s) { sqlite3_close(db); return JS_EXCEPTION; }
    s->db = db;
    int32_t class_id = sqlite_ctx_id(ctx);
    if (class_id < 0) return JS_ThrowTypeError(ctx, "sqlite context is not initialized");
    JSValue obj = JS_NewObjectClass(ctx, (JSClassID)class_id);
    if (JS_IsException(obj)) { sqlite3_close(db); js_free(ctx, s); return obj; }
    JS_SetOpaque(obj, s);
    return obj;
}

static JSValue js_sqlite_exec(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    qz_sqlite_db *s = sqlite_db_of(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    if (argc < 1) return JS_ThrowTypeError(ctx, "exec(sql) requires a SQL string");
    const char *sql = JS_ToCString(ctx, argv[0]);
    if (!sql) return JS_EXCEPTION;
    char *errmsg = NULL;
    int rc = sqlite3_exec(s->db, sql, NULL, NULL, &errmsg);
    JS_FreeCString(ctx, sql);
    if (rc != SQLITE_OK) {
        JSValue err = sqlite_throw(ctx, "exec", errmsg ? errmsg : sqlite3_errmsg(s->db));
        sqlite3_free(errmsg);
        return err;
    }
    return JS_UNDEFINED;
}

static JSValue js_sqlite_run(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    qz_sqlite_db *s = sqlite_db_of(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    if (argc < 1) return JS_ThrowTypeError(ctx, "run(sql, params?) requires a SQL string");
    const char *sql = JS_ToCString(ctx, argv[0]);
    if (!sql) return JS_EXCEPTION;
    sqlite3_stmt *st = NULL;
    int rc = sqlite3_prepare_v2(s->db, sql, -1, &st, NULL);
    JS_FreeCString(ctx, sql);
    if (rc != SQLITE_OK) return sqlite_throw(ctx, "prepare", sqlite3_errmsg(s->db));
    if (argc > 1 && sqlite_bind_args(ctx, st, argv[1]) != 0) {
        sqlite3_finalize(st);
        return sqlite_throw(ctx, "bind", sqlite3_errmsg(s->db));
    }
    rc = sqlite3_step(st);
    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        JSValue err = sqlite_throw(ctx, "run", sqlite3_errmsg(s->db));
        sqlite3_finalize(st);
        return err;
    }
    sqlite3_finalize(st);
    JSValue out = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, out, "changes", JS_NewFloat64(ctx, (double)sqlite3_changes(s->db)));
    JS_SetPropertyStr(ctx, out, "lastInsertRowid",
                      JS_NewFloat64(ctx, (double)sqlite3_last_insert_rowid(s->db)));
    return out;
}

/* get: first row; all: every row. */
static JSValue sqlite_query(JSContext *ctx, JSValueConst this_val, JSValueConst *argv,
                            int argc, int first_only)
{
    qz_sqlite_db *s = sqlite_db_of(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    if (argc < 1) return JS_ThrowTypeError(ctx, "query requires a SQL string");
    const char *sql = JS_ToCString(ctx, argv[0]);
    if (!sql) return JS_EXCEPTION;
    sqlite3_stmt *st = NULL;
    int rc = sqlite3_prepare_v2(s->db, sql, -1, &st, NULL);
    JS_FreeCString(ctx, sql);
    if (rc != SQLITE_OK) return sqlite_throw(ctx, "prepare", sqlite3_errmsg(s->db));
    if (argc > 1 && sqlite_bind_args(ctx, st, argv[1]) != 0) {
        sqlite3_finalize(st);
        return sqlite_throw(ctx, "bind", sqlite3_errmsg(s->db));
    }
    JSValue out = first_only ? JS_UNDEFINED : JS_NewArray(ctx);
    uint32_t at = 0;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        JSValue row = sqlite_row_to_js(ctx, st);
        if (JS_IsException(row)) { JS_FreeValue(ctx, out); sqlite3_finalize(st); return row; }
        if (first_only) { out = row; break; }
        JS_SetPropertyUint32(ctx, out, at++, row);
    }
    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        JSValue err = sqlite_throw(ctx, "step", sqlite3_errmsg(s->db));
        JS_FreeValue(ctx, out);
        sqlite3_finalize(st);
        return err;
    }
    sqlite3_finalize(st);
    return out;
}

static JSValue js_sqlite_get(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    return sqlite_query(ctx, this_val, argv, argc, 1);
}

static JSValue js_sqlite_all(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    return sqlite_query(ctx, this_val, argv, argc, 0);
}

static JSValue js_sqlite_close(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)argc; (void)argv;
    qz_sqlite_db *s = sqlite_db_of(ctx, this_val);
    if (!s) return JS_EXCEPTION;
    if (s->db) { sqlite3_close_v2(s->db); s->db = NULL; }
    return JS_UNDEFINED;
}

static int sqlite_ext_init(qz_ext_t *ext, qz_t *rt)
{
    JSContext *ctx = qz_get_active_jsctx(rt);
    if (!ctx) return -1;
    JSRuntime *jrt = JS_GetRuntime(ctx);
    JSClassID class_id = 0;
    JSClassDef def = { .class_name = "SqliteDB", .finalizer = js_sqlite_db_finalizer };
    JS_NewClassID(jrt, &class_id);
    if (JS_NewClass(jrt, class_id, &def) < 0) return -1;
    if (g_sqlite_id_count < QZ_SQLITE_MAX_CLASSES)
        g_sqlite_ids[g_sqlite_id_count++] = class_id;
    JSValue proto = JS_NewObject(ctx);
    if (JS_IsException(proto)) return -1;
    JS_SetPropertyStr(ctx, proto, "exec", JS_NewCFunction(ctx, js_sqlite_exec, "exec", 1));
    JS_SetPropertyStr(ctx, proto, "run", JS_NewCFunction(ctx, js_sqlite_run, "run", 2));
    JS_SetPropertyStr(ctx, proto, "get", JS_NewCFunction(ctx, js_sqlite_get, "get", 2));
    JS_SetPropertyStr(ctx, proto, "all", JS_NewCFunction(ctx, js_sqlite_all, "all", 2));
    JS_SetPropertyStr(ctx, proto, "close", JS_NewCFunction(ctx, js_sqlite_close, "close", 0));
    JS_SetClassProto(ctx, class_id, proto);

    JSValue global = JS_GetGlobalObject(ctx);
    JSValue sqlite = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, sqlite, "open", JS_NewCFunction(ctx, js_sqlite_open, "open", 1));
    JS_SetPropertyStr(ctx, global, "sqlite", sqlite);
    /* This context's class id: stored on the internal namespace, never globalThis. */
    JSValue intr = qz_ctx_get_internal_obj(ctx);
    if (JS_IsObject(intr))
        JS_SetPropertyStr(ctx, intr, "__qz_sqlite_id", JS_NewInt32(ctx, (int32_t)class_id));
    JS_FreeValue(ctx, intr);
    JS_FreeValue(ctx, global);
    (void)ext;
    return 0;
}

static void sqlite_ext_destroy(qz_ext_t *ext, qz_t *rt) { (void)ext; (void)rt; }
static int sqlite_ext_suspend(qz_ext_t *ext, qz_t *rt) { (void)ext; (void)rt; return 0; }
static int sqlite_ext_resume(qz_ext_t *ext, qz_t *rt) { (void)ext; (void)rt; return 0; }

#endif /* QZ_WITH_SQLITE */

const qz_ext_t qz_sqlite_ext = {
    .name = "sqlite",
#if QZ_WITH_SQLITE
    .init = sqlite_ext_init,
    .destroy = sqlite_ext_destroy,
    .suspend = sqlite_ext_suspend,
    .resume = sqlite_ext_resume,
#else
    .init = NULL,
    .destroy = NULL,
    .suspend = NULL,
    .resume = NULL,
#endif
    .user_data = NULL,
};
