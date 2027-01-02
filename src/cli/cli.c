/*
 * qzjs CLI — standalone WinterTC runtime
 * Usage: qzjs [options] [script.js [args...]] | qzjs -e 'code'
 *        qzjs (no arguments) → REPL
 */
#define _POSIX_C_SOURCE 200809L

#include <qzjs/qzjs.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <poll.h>
#include <stdint.h>

/* Single source for the version number = project(... VERSION ...) in
 * CMakeLists, injected as a compile-time macro. Under a cmake build both the
 * qz_cli and qzjs targets inject QZ_VERSION (the qzjs library's PRIVATE macro
 * does not reach this file — it is compiled in the executable target).
 *
 * A missing macro = a manual cc build. NO literal fallback: the old version
 * hardcoded "0.2.0" here, and after the real source moved to 0.3.0
 * --version still printed 0.2.0 with the build system none the wiser — exactly
 * the silent drift "single source for the version" exists to prevent. Better
 * that a manual builder sees an explicit missing-macro error. */
#ifndef QZ_VERSION
#error "QZ_VERSION is not defined: build with CMake (project(VERSION) is the single source of truth). For a manual build, pass -DQZ_VERSION=\"x.y.z\" explicitly."
#endif
#define QZ_CLI_VERSION "qzjs " QZ_VERSION

/* M-P7: the CLI is a zero-libuv pure-poll host — it calls no uv API, and
 * outbound messages are consumed through the qz_recv_message mailbox (same
 * shape for both process models). The qzjs library manages its own threads
 * and loop; the CLI only waits on its own mailbox fd. */

/* CTL-2: control-plane tier / endpoint path (--control-plane / --control-pipe,
 * parsed in main, applied to qz_config_t in run_code). -1 = default (OFF). */
static int g_control_plane = -1;
static const char *g_control_pipe = NULL;
/* Deterministic random source (--seed=N): when !=0 the runtime context uses it
 * as the initial random_state → Math.random() and object property enumeration
 * order become reproducible run to run (qz_config_t.random_seed). */
static uint64_t g_random_seed = 0;
/* Strict mode (--strict-sandbox=PATH): safely run third-party/untrusted code.
 * fs confined to the root, processSpawn only qzjs-rt, env allowlist, network
 * denied unless QZ_STRICT_NET lists host:port entries. The env allowlist
 * defaults to {PATH,HOME,LANG}; QZ_STRICT_ENV overrides it as a comma-separated
 * list; QZ_STRICT_NET is a comma-separated host:port allowlist (unset = deny all). */
static const char *g_strict_root = NULL;
static char **g_strict_env_allow = NULL;
static char **g_strict_net_allow = NULL;
/* --ca <file>: TLS client appended PEM CA root (additive to system CAs). */
static const char *g_ca_file = NULL;

static void usage(FILE *out) {
    fprintf(out,
        "Usage: qzjs [options] [script.js [args...]]\n"
        "       qzjs --bytecode <file.bc> [args...]\n"
        "       qzjs --compile <in.js> -o <out.bc>\n"
        "       qzjs            (start REPL)\n"
        "\n"
        "Options:\n"
        "  -e, --eval <code>   evaluate <code> and exit\n"
        "  --bytecode <file.bc>\n"
        "                      run a precompiled bytecode file (from --compile or\n"
        "                      qjsc -b; bytecode is NOT portable across qzjs versions)\n"
        "  --compile <in.js>   compile JS source to a bytecode file\n"
        "  -o <out.bc>         output path for --compile (default <in.js>.bc)\n"
        "  --seed=<u64>        deterministic RNG seed: Math.random() and object\n"
        "                      property enumeration order become reproducible\n"
        "                      (0 = seed from the clock, the default)\n"
        "  --gc-threshold=<bytes>\n"
        "                      engine threshold-GC safety net for long-running\n"
        "                      hosts (default 16MiB; 0 = off, deterministic\n"
        "                      GC only via qz_gc / control-plane \"gc\")\n"
        "  --control-plane=<off|in-proc|local>\n"
        "                      control-plane tier (default off); local exposes\n"
        "                      an AF_UNIX endpoint (see qzjs-ctl)\n"
        "  --control-pipe=<path>\n"
        "                      endpoint path (default /tmp/qzjs-<pid>-<n>.ctl)\n"
        "  --ca <file.pem>     TLS client: append PEM CAs to trust store\n"
        "                      (adds to system CAs; for self-signed / private PKI)\n"
        "  --strict-sandbox=<dir>\n"
        "                      strict mode: confine fs to <dir>, spawn only\n"
        "                      qzjs-rt, expose only allowlisted env (env: QZ_STRICT_ENV,\n"
        "                      default PATH,HOME,LANG), deny network unless\n"
        "                      QZ_STRICT_NET=host:port,... allows it. Use for untrusted scripts.\n"
        "  -h, --help          show this help\n"
        "  -v, --version       show version\n"
        "\n"
        "Runs a WinterTC-compatible JavaScript runtime (fetch, crypto,\n"
        "streams, timers, fs, ...). No Node.js APIs (process, require, ...).\n");
}

/* ── host state and message channel ── */

typedef struct {
    int done;           /* atomic: eval finished (incl. error) — qzjs thread writes, main spins */
    int exit_code;      /* script error → 1 (qzjs thread writes, main reads after done) */
    int reported;       /* main thread: exit_code/result already printed (dedups wait_idle crash reports) */
    char result[8192];  /* eval result: the "v" value (ok) or "e" message (error), decoded */
} cli_host_t;

/* Extract the JSON string literal at *s (which starts with a double quote)
 * into out, decoding escapes (\", \\, \n, \r, \t, \uXXXX). Returns the
 * decoded length, or -1 on malformed input. Used to pull the v/e fields out
 * of the {"ok":...,"v":...,"e":...} eval envelope for the REPL.
 *
 * Why it stays in the CLI (no cJSON, no JS_ParseJSON): cli.c deliberately
 * includes only the public header qzjs/qzjs.h and is libqzjs's dogfood host
 * (neither engine-internal APIs nor library-internal dependencies are visible
 * to it); mailbox consumption happens in the host's own wait loop, not inside
 * the engine. Ruling: docs/architecture/c-js-layering.md §6.6. */
static int json_unescape(const char *s, char *out, size_t out_cap) {
    if (!s || *s != '"') {
        return -1;
    }
    s++;
    size_t n = 0;
    while (*s && *s != '"' && n + 3 < out_cap) {
        if (*s != '\\') {
            out[n++] = *s++;
            continue;
        }
        s++; /* backslash */
        switch (*s) {
        case '"': out[n++] = '"'; s++; break;
        case '\\': out[n++] = '\\'; s++; break;
        case '/':  out[n++] = '/';  s++; break;
        case 'n':  out[n++] = '\n'; s++; break;
        case 'r':  out[n++] = '\r'; s++; break;
        case 't':  out[n++] = '\t'; s++; break;
        case 'u': {
            unsigned code = 0;
            for (int i = 0; i < 4; i++) {
                char c = s[1 + i];
                unsigned d;
                if (c >= '0' && c <= '9') d = (unsigned)(c - '0');
                else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F') d = (unsigned)(c - 'A' + 10);
                else return -1;
                code = (code << 4) | d;
            }
            /* UTF-16 code unit → UTF-8 (only BMP, matching JSON.stringify
             * default for non-surrogate code points) */
            if (code < 0x80) {
                out[n++] = (char)code;
            } else if (code < 0x800) {
                out[n++] = (char)(0xC0 | (code >> 6));
                out[n++] = (char)(0x80 | (code & 0x3F));
            } else {
                out[n++] = (char)(0xE0 | (code >> 12));
                out[n++] = (char)(0x80 | ((code >> 6) & 0x3F));
                out[n++] = (char)(0x80 | (code & 0x3F));
            }
            s += 5;
            break;
        }
        default:
            return -1;
        }
    }
    if (*s != '"') {
        return -1;
    }
    out[n] = '\0';
    return (int)n;
}

/* Mailbox consumption (M-P7): the JSON the host gets from qz_recv_message is
 * decoded here.
 * CLI receives eval results.
 * json: {"ok":true,"v":"..."} or {"ok":false,"e":"..."}.
 * Decodes the v/e payload into host->result for printing by the caller
 * (script mode prints errors to stderr; the REPL prints every result). */
static void cli_consume_msg(cli_host_t *h, const char *json, size_t len) {
    if (!h) return;
    /* Exact prefix match: the envelope is produced by JSON.stringify, has no
     * spaces, and always starts with {"ok":true or {"ok":false. A strstr
     * substring match would misfire — the body of an error message or a
     * success value may contain the text "ok":false.
     * M-P4 §9.3: when the main-RT exits unexpectedly the mailbox receives
     * {"type":"error","error":<msg>} (rt_host.c crash detection) — the same
     * exact-prefix test, surfaced faithfully (print + exit code 1), same shape
     * as the bad-json path (qz_dispatch_message). */
    if (strncmp(json, "{\"type\":\"error\"", 14) == 0) {
        const char *ef = strstr(json, "\"error\":");
        if (ef && json_unescape(ef + 8, h->result, sizeof(h->result)) >= 0) {
            h->exit_code = 1;
        } else {
            size_t cap = sizeof(h->result) - 1;
            if (len > cap) len = cap;
            memcpy(h->result, json, len);
            h->result[len] = '\0';
            h->exit_code = 1;
        }
        __atomic_store_n(&h->done, 1, __ATOMIC_RELEASE);
        return;
    }
    int is_error = (strncmp(json, "{\"ok\":false", 11) == 0);
    /* The envelope is {"ok":true,"v":"..."} or {"ok":false,"e":"..."}.
     * v/e hold JSON strings (the bootstrap wraps eval's value in
     * JSON.stringify). The key with its quotes and colon is 4 chars
     * (`"v":`), so the value string literal starts at field + 4.
     * When eval returns undefined, JSON.stringify(undefined) is undefined
     * and the v field is absent — that is a SUCCESS, not an error. */
    const char *field = is_error ? strstr(json, "\"e\":")
                                : strstr(json, "\"v\":");
    if (field && json_unescape(field + 4, h->result, sizeof(h->result)) >= 0) {
        h->exit_code = is_error ? 1 : 0;
        /* node-compat process.exit has no runtime exit channel: it throws a
         * marker error, and the CLI turns it into the real exit code without
         * printing a stack. */
        if (is_error) {
            const char *mk = strstr(h->result, "__QZ_EXIT__");
            if (mk) {
                h->exit_code = atoi(mk + 11);
                h->result[0] = '\0';
            }
        }
    } else if (is_error) {
        /* e field missing or malformed — surface the raw envelope */
        size_t cap = sizeof(h->result) - 1;
        if (len > cap) len = cap;
        memcpy(h->result, json, len);
        h->result[len] = '\0';
        h->exit_code = 1;
    } else {
        /* ok, but no v field (eval returned undefined) — print nothing */
        h->result[0] = '\0';
        h->exit_code = 0;
    }
    __atomic_store_n(&h->done, 1, __ATOMIC_RELEASE);
}

/* ── mailbox consume protocol (qzjs.h mailbox section): ① drain recv(0) →
 * ② clear the fd count until EAGAIN → ③ re-check recv(0); if any, back to ①,
 * only poll when none. An optional done predicate short-circuits. Returns
 * 1 = done hit. */
static int cli_drain_mbox(qz_t *rt, cli_host_t *h,
                          int (*done)(const cli_host_t *)) {
    int fd = qz_message_fd(rt);
    for (;;) {
        char *json = NULL; size_t len = 0;
        if (qz_recv_message(rt, &json, &len, 0) != 0) return 0;
        cli_consume_msg(h, json, len);
        qz_free_message(json);
        if (done && done(h)) return 1;
        uint64_t cnt;
        while (fd >= 0 && read(fd, &cnt, sizeof cnt) > 0) {}
    }
}

/* Wait for the eval reply (host.done): drain → poll the mailbox fd → re-check;
 * pure poll host, no uv dependency. */
static int cli_done_flag(const cli_host_t *h) {
    return __atomic_load_n(&h->done, __ATOMIC_ACQUIRE);
}

static void cli_wait_done(qz_t *rt, cli_host_t *h) {
    for (;;) {
        if (cli_drain_mbox(rt, h, cli_done_flag)) return;
        int fd = qz_message_fd(rt);
        if (fd < 0) { sched_yield(); continue; }   /* no fd fallback: poll */
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int rc = poll(&pfd, 1, 50);                /* short tick: done can also be set externally */
        if (rc > 0) {
            uint64_t cnt;
            while (read(fd, &cnt, sizeof cnt) > 0) {}
        }
    }
}

/* ── WinterTC bridge + onmessage command channel ──
 * - globalThis.arguments: script args (no runtime parts; aligned with the
 *   WinterCG proposal-cli-api direction; excludes the executable and path)
 * - globalThis.env: environment key-values (minimal form)
 * - onmessage eval command channel: host posts {"cmd":"eval","code":...,
 *   "file":<source path>|null}
 *   → JS eval → postMessage({ok, v|e})
 *   file is the source file of this code. With file it uses nativeEvalScript,
 *   so the engine names this evaluation by its real path — stack frames and
 *   breakpoints both match the JS_Eval source name exactly (qz_debug.h); without
 *   it, a breakpoint set on the real path never hits. No file (-e / REPL)
 *   keeps (0, eval).
 * ARGS_JSON / ENV_JSON are substituted at runtime by build_bootstrap(). */
static const char *kCliBootstrap =
    "globalThis.arguments = %s;\n"
    "globalThis.env = %s;\n"
    "globalThis.onmessage = function (e) {\n"
    "  var d = e.data;\n"
    "  if (d && d.cmd === 'eval') {\n"
    "    try {\n"
    "      var r = d.file && globalThis.qzjs && typeof globalThis.qzjs.evalScript === 'function'\n"
    "        ? globalThis.qzjs.evalScript(d.code, d.file) : (0, eval)(d.code);\n"
    // A late rejection from an async IIFE never comes back to the eval envelope:
    // attach a rejection handler, turn it into an error frame, and the CLI exits
    // with code 1 on its final drain (the engine does not dispatch
    // unhandledrejection, so this is the only place to catch it).
    "      if (r && typeof r.then === 'function') {\n"
    "        r.then(null, function (err) {\n"
    "          try { postMessage({type: 'error', error: String(err)}); } catch (_) {}\n"
    "        });\n"
    "      }\n"
    "      postMessage({ok: true, v: JSON.stringify(r)});\n"
    "    }\n"
    "    catch (err) { postMessage({ok: false, e: String(err)}); }\n"
    "  }\n"
    "};\n";
/* C string → JSON string literal (with surrounding quotes; escapes backslash,
 * quotes, control chars). Returns a malloc'd string; same semantics as
 * test_host.h's JSON_string.
 * Why it stays in C: the call sites build_bootstrap/run_code/repl construct the
 * bootstrap before qz_create — the engine does not exist yet at that point
 * (circular dependency), so JS.stringify is unavailable; and the CLI is a
 * dogfood host that does not touch engine-internal APIs — cJSON is a libqzjs
 * internal dependency (not part of the public interface), and the example host
 * does not pull it in (see the json_unescape comment, §6.6). */
static char *json_escape(const char *s) {
    size_t n = strlen(s) * 6 + 3;
    char *out = malloc(n);
    if (!out) {
        /* Diagnostics carry their own location and context: which capability,
         * expected vs actual */
        fprintf(stderr, "qzjs: out of memory allocating %zu bytes for JSON-escaped string\n", n);
        return NULL;
    }
    char *p = out;
    *p++ = '"';
    for (const unsigned char *c = (const unsigned char *)s; *c; c++) {
        switch (*c) {
        case '\\': *p++ = '\\'; *p++ = '\\'; break;
        case '"':  *p++ = '\\'; *p++ = '"'; break;
        case '\n': *p++ = '\\'; *p++ = 'n'; break;
        case '\r': *p++ = '\\'; *p++ = 'r'; break;
        case '\t': *p++ = '\\'; *p++ = 't'; break;
        default:
            if (*c < 0x20) p += sprintf(p, "\\u%04x", (unsigned)*c);
            else *p++ = (char)*c;
        }
    }
    *p++ = '"';
    *p = 0;
    return out;
}

/* build the bootstrap, injecting arguments/env (Task 7: per the WinterCG
 * proposal-cli-api direction, globalThis.arguments holds the script args —
 * excluding the executable and script path — and globalThis.env the process
 * environment as a plain object). */
static char *build_bootstrap(const char *const *args, int nargs,
                             const char *const *env_allow) {
    /* arguments → JSON array literal [ "a", "b" ] */
    size_t args_cap = 8;
    for (int i = 0; i < nargs; i++) {
        args_cap += strlen(args[i]) * 6 + 3;
    }
    char *args_json = malloc(args_cap + 1);
    if (!args_json) {
        fprintf(stderr, "qzjs: out of memory allocating %zu bytes for arguments JSON\n", args_cap + 1);
        return NULL;
    }
    char *p = args_json;
    *p++ = '[';
    for (int i = 0; i < nargs; i++) {
        if (i) *p++ = ',';
        char *q = json_escape(args[i]);
        if (!q) {
            free(args_json);
            return NULL;
        }
        size_t ql = strlen(q);
        memcpy(p, q, ql);
        p += ql;
        free(q);
    }
    *p++ = ']';
    *p = '\0';

    /* env → JSON object literal { "KEY": "VAL", ... } (minimal form) */
    extern char **environ;
    size_t env_cap = 64;
    for (char **e = environ; e && *e; e++) {
        env_cap += strlen(*e) * 6 + 8;
    }
    char *env_json = malloc(env_cap + 1);
    if (!env_json) {
        fprintf(stderr, "qzjs: out of memory allocating %zu bytes for env JSON\n", env_cap + 1);
        free(args_json);
        return NULL;
    }
    p = env_json;
    *p++ = '{';
    int first = 1;
    for (char **e = environ; e && *e; e++) {
        const char *eq = strchr(*e, '=');
        if (!eq) continue;
        size_t klen = (size_t)(eq - *e);
        if (env_allow) {
            /* strict allowlist: skip KEY when not in the allowed list. Strict
             * but with an empty allowlist ({NULL}) → globalThis.env gets {},
             * leaking not a single variable. */
            int hit = 0;
            for (const char *const *a = env_allow; *a; a++) {
                if (strlen(*a) == klen && memcmp(*a, *e, klen) == 0) { hit = 1; break; }
            }
            if (!hit) continue;
        }
        char *k = malloc(klen + 1);
        if (!k) {
            fprintf(stderr, "qzjs: out of memory allocating %zu bytes for env key\n", klen + 1);
            free(args_json);
            free(env_json);
            return NULL;
        }
        memcpy(k, *e, klen);
        k[klen] = '\0';
        if (!first) *p++ = ',';
        first = 0;
        char *qk = json_escape(k);
        char *qv = json_escape(eq + 1);
        if (!qk || !qv) {
            /* With context: name which env var failed, and at what stage */
            fprintf(stderr, "qzjs: out of memory JSON-escaping env var '%s'\n", k);
            free(k); free(qk); free(qv);
            free(args_json);
            free(env_json);
            return NULL;
        }
        size_t qkl = strlen(qk), qvl = strlen(qv);
        memcpy(p, qk, qkl); p += qkl;
        *p++ = ':'; *p++ = ' ';
        memcpy(p, qv, qvl); p += qvl;
        free(k); free(qk); free(qv);
    }
    *p++ = '}';
    *p = '\0';

    size_t total = strlen(kCliBootstrap) + strlen(args_json) +
                   strlen(env_json) + 32;
    char *bootstrap = malloc(total);
    if (!bootstrap) {
        /* snprintf(NULL, ...) is UB — it must be stopped before the dereference */
        fprintf(stderr, "qzjs: out of memory allocating %zu bytes for bootstrap\n", total);
        free(args_json);
        free(env_json);
        return NULL;
    }
    snprintf(bootstrap, total, kCliBootstrap, args_json, env_json);
    free(args_json);
    free(env_json);
    return bootstrap;
}

/* shared execution path: create runtime → eval code → wait for result (mailbox
 * consumption) → wait_idle → drain and print → free. M-P7: the CLI is a
 * zero-libuv pure-poll host, host state is held locally (no callbacks, no
 * runtime_data). */
/* e2e/test hook: QZ_WORKER_BACKEND=process|thread overrides the worker backend
 * (default follows the compilation model: ISOLATED build = PROCESS, THREAD build
 * = THREAD). The THREAD override serves §1.5 two-backend parity: run the same
 * script on both backends and compare stdout line by line. */
static void apply_worker_backend(qz_config_t *cfg) {
    const char *wb = getenv("QZ_WORKER_BACKEND");
    if (!wb) return;
    if (strcmp(wb, "process") == 0)
        cfg->worker_backend = QZ_WORKER_BACKEND_PROCESS;
    else if (strcmp(wb, "thread") == 0)
        cfg->worker_backend = QZ_WORKER_BACKEND_THREAD;
}

/* CTL-2: apply the --control-plane/--control-pipe parsed by main to the config.
 * The LOCAL tier makes the runtime expose a local endpoint (listened to by the
 * main-RT under ISOLATED). */
static void apply_control_plane(qz_config_t *cfg) {
    if (g_control_plane >= 0) cfg->control_plane = g_control_plane;
    cfg->control_pipe_path = g_control_pipe;
}

/* Deterministic random (--seed=N → qz_config_t.random_seed). 0 = seed from the clock (default). */
static void apply_random_seed(qz_config_t *cfg) {
    if (g_random_seed) cfg->random_seed = g_random_seed;
}

/* Threshold GC safety net (--gc-threshold=N → qz_config_t.gc_threshold).
 *
 * The library default gc_threshold == 0 turns off the engine's implicit GC
 * (the default for deterministic memory, see qzjs.h): collection only happens
 * at points the host drives explicitly. But the CLI is a long-running host
 * (server / REPL) that never calls qz_gc(), so reference cycles just
 * accumulate: measured 235MB heap after 50k empty pipeTo calls, all reclaimable
 * by forcing one GC (→1.1MB) — not a real leak, but a missing collection
 * point. The CLI enables threshold GC by default as a safety net (the engine
 * collects under allocation pressure, threshold adapting at ×1.5 of the live
 * set); embedders keep the library default. --gc-threshold=0 turns it off
 * explicitly, restoring determinism. */
static size_t g_gc_threshold = 16 * 1024 * 1024;
static void apply_gc_safety_net(qz_config_t *cfg) {
    cfg->gc_threshold = g_gc_threshold;
}

/* Strict mode application (--strict-sandbox parsed in main, applied to config
 * in run_code). env allowlist: QZ_STRICT_ENV overrides the default
 * {PATH,HOME,LANG} as a comma-separated list. */
static const char *const *strict_env_allow(void) {
    if (!g_strict_root) return NULL;              /* not strict = NULL (inject everything) */
    if (g_strict_env_allow)                        /* idempotent: shared by run_code/repl/bytecode */
        return (const char *const *)g_strict_env_allow;
    const char *spec = getenv("QZ_STRICT_ENV");
    if (!spec || !*spec) spec = "PATH,HOME,LANG";
    size_t n = 1;
    for (const char *c = spec; *c; c++) if (*c == ',') n++;
    g_strict_env_allow = (char **)calloc(n + 1, sizeof(char *));
    if (!g_strict_env_allow) return NULL;
    size_t i = 0;
    const char *start = spec;
    for (;;) {
        const char *comma = strchr(start, ',');
        size_t len = comma ? (size_t)(comma - start) : strlen(start);
        if (len) {
            char *tok = (char *)malloc(len + 1);
            if (tok) {
                memcpy(tok, start, len);
                tok[len] = '\0';
                g_strict_env_allow[i++] = tok;
            }
        }
        if (!comma) break;
        start = comma + 1;
    }
    return (const char *const *)g_strict_env_allow;
}

/* Strict network allowlist (QZ_STRICT_NET): comma-separated host:port entries.
 * Unset/empty → NULL, which strict mode treats as deny-all network. */
static const char *const *strict_net_allow(void) {
    if (!g_strict_root) return NULL;
    if (g_strict_net_allow)
        return (const char *const *)g_strict_net_allow;
    const char *spec = getenv("QZ_STRICT_NET");
    if (!spec || !*spec) return NULL;
    size_t n = 1;
    for (const char *c = spec; *c; c++) if (*c == ',') n++;
    g_strict_net_allow = (char **)calloc(n + 1, sizeof(char *));
    if (!g_strict_net_allow) return NULL;
    size_t i = 0;
    const char *start = spec;
    for (;;) {
        const char *comma = strchr(start, ',');
        size_t len = comma ? (size_t)(comma - start) : strlen(start);
        if (len) {
            char *tok = (char *)malloc(len + 1);
            if (tok) {
                memcpy(tok, start, len);
                tok[len] = '\0';
                g_strict_net_allow[i++] = tok;
            }
        }
        if (!comma) break;
        start = comma + 1;
    }
    return (const char *const *)g_strict_net_allow;
}

/* Strict mode application (--strict-sandbox parsed in main, applied to config
 * by each entry point). */
static void apply_strict_mode(qz_config_t *cfg) {
    if (!g_strict_root) return;
    static const char *strict_fs[2] = { NULL, NULL };
    strict_fs[0] = g_strict_root;
    cfg->strict_mode = 1;
    cfg->sandbox_root = g_strict_root;
    cfg->fs_allowlist = (const char *const *)strict_fs;
    cfg->env_allowlist = strict_env_allow();
    cfg->net_allowlist = strict_net_allow();
    /* Under ISOLATED, JS runs in the qzjs-rt subprocess (exec rebuilds the rt
     * itself and does not inherit the parent cfg) — so it is passed via
     * environment variables and read back by rt_main.c at startup. exec keeps
     * environ. */
    setenv("QZ_STRICT_SANDBOX", g_strict_root, 1);
    const char *spec = getenv("QZ_STRICT_ENV");
    setenv("QZ_STRICT_ENV", spec && *spec ? spec : "PATH,HOME,LANG", 1);
}

/* file: the source path of this code (script mode = the script path in argv;
 * -e / REPL pass NULL). It is sent to the runtime as the eval channel's "file"
 * field, and the engine uses it to name this evaluation, so stack frames /
 * Error().stack / debugger breakpoints recognize the real file (otherwise
 * everything is "<input>"). */
/* Inject --ca PEM file into runtime trust store. CLI is a real host
 * consumer: --ca lets ops run fetch under self-signed / private PKI
 * without installing into /etc/ssl/certs. Failure exits 2 so scripts
 * catch it rather than silently proceeding with no trust. */
static void apply_ca_bundle(qz_t *rt)
{
    if (!g_ca_file) return;
    FILE *f = fopen(g_ca_file, "rb");
    if (!f) { fprintf(stderr, "qzjs: --ca: cannot read %s\n", g_ca_file); exit(2); }
    if (fseek(f, 0, SEEK_END) != 0) { fprintf(stderr, "qzjs: --ca: seek failed\n"); fclose(f); exit(2); }
    long sz = ftell(f);
    if (sz < 0) { fprintf(stderr, "qzjs: --ca: ftell failed\n"); fclose(f); exit(2); }
    rewind(f);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fprintf(stderr, "qzjs: --ca: out of memory\n"); fclose(f); exit(2); }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = '\0';
    int rc = qz_add_ca_pem(rt, buf);
    free(buf);
    if (rc != 0) { fprintf(stderr, "qzjs: --ca: failed to load CA bundle\n"); exit(2); }
}

static int run_code(const char *code, const char *file,
                    const char *const *args, int nargs) {
    cli_host_t host = {0};

    qz_config_t cfg;
    qz_config_init(&cfg);
    apply_worker_backend(&cfg);
    apply_control_plane(&cfg);
    apply_random_seed(&cfg);
    apply_gc_safety_net(&cfg);
    apply_strict_mode(&cfg);
    /* In strict mode the env allowlist is non-NULL (possibly an empty table
     * {NULL} → inject {}); non-strict passes NULL → build_bootstrap keeps the
     * existing full environ injection. */
    const char *const *env_allow =
        cfg.strict_mode ? (cfg.env_allowlist ? cfg.env_allowlist
                                             : (const char *const[]){NULL})
                        : NULL;
    char *bootstrap = build_bootstrap(args, nargs, env_allow);
    if (!bootstrap) {
        /* build_bootstrap already printed a contextual OOM diagnostic; here we
         * only need to exit with failure, never silently degrade to "a
         * bootstrap without arguments/env/onmessage". */
        return 1;
    }
    cfg.initial_script = bootstrap;

    qz_t *rt = qz_create(&cfg);
    free(bootstrap);
    if (!rt) {
        fprintf(stderr, "qzjs: runtime init failed\n");
        return 1;
    }
    apply_ca_bundle(rt);
    char *cmd_json = json_escape(code);
    if (!cmd_json) {
        fprintf(stderr, "qzjs: out of memory\n");
        qz_wait_idle(rt);
        qz_free(rt);
        return 1;
    }
    char *file_json = file ? json_escape(file) : NULL;
    if (file && !file_json) {
        free(cmd_json);
        fprintf(stderr, "qzjs: out of memory\n");
        qz_wait_idle(rt);
        qz_free(rt);
        return 1;
    }
    /* json_escape's upper bound is strlen*6+3, so allocate by the actual
     * cmd_json/file_json lengths plus the fixed envelope overhead (the old
     * strlen*2+64 could overflow). The snprintf return value is checked to
     * prevent truncation. */
    size_t cmd_cap = strlen(cmd_json) + (file_json ? strlen(file_json) : 4) + 64;
    char *cmd = malloc(cmd_cap);
    if (!cmd) {
        free(cmd_json);
        free(file_json);
        fprintf(stderr, "qzjs: out of memory\n");
        qz_wait_idle(rt);
        qz_free(rt);
        return 1;
    }
    int wrote = snprintf(cmd, cmd_cap,
                         "{\"cmd\":\"eval\",\"file\":%s,\"code\":%s}",
                         file_json ? file_json : "null", cmd_json);
    free(cmd_json);
    free(file_json);
    if (wrote < 0 || (size_t)wrote >= cmd_cap) {
        free(cmd);
        fprintf(stderr, "qzjs: out of memory\n");
        qz_wait_idle(rt);
        qz_free(rt);
        return 1;
    }
    if (qz_post_message(rt, cmd, strlen(cmd)) != 0) {
        /* A failed post must be reported: cli_wait_done is an unbounded
         * for(;;), and waiting for a receipt that never arrives is a hang.
         * Also, the only failure causes are OOM / length overflow — both mean
         * memory is tight enough that the host should know. */
        free(cmd);
        fprintf(stderr, "qzjs: failed to post command to runtime\n");
        qz_wait_idle(rt);
        qz_free(rt);
        return 1;
    }
    free(cmd);

    /* Wait for the eval reply: drain the mailbox → poll the wakeup fd →
     * re-check (consume protocol). */
    cli_wait_done(rt, &host);
    int exit_code = host.exit_code;
    if (exit_code) {
        /* script error — cli_consume_msg decoded the "e" payload into result */
        fprintf(stderr, "%s\n", host.result);
        host.reported = 1;
    }

    /* wait for pending async work (fetch/timer) to complete; the runtime
     * auto-exits when the loop is empty and the thread is joined here. Do not
     * call qz_destroy after this (would double-join); free the struct only.
     * M-P4 §9.3: if the main-RT crashes in the meantime (kill -9 / segfault) an
     * error frame enters the mailbox (rt_host.c; it must already be in place
     * when wait_idle returns) — the final drain reports it now (the script's
     * own error was already printed above, deduped by reported), and the exit
     * code takes the final value (non-zero, so the host sees the crash). */
    qz_wait_idle(rt);
    cli_drain_mbox(rt, &host, NULL);
    if (host.exit_code && !host.reported) {
        fprintf(stderr, "%s\n", host.result);
        host.reported = 1;
    }
    exit_code = host.exit_code;
    qz_free(rt);
    return exit_code;
}

/* ── Task 6: interactive REPL (no script / no -e) ──
 * Banner → read a line → eval over the onmessage channel → print the result
 * (the decoded "v" or "e") → repeat; Ctrl-D/EOF exits. The runtime stays
 * alive for the whole session (no wait_idle); qz_destroy on exit. */
static int repl_loop(void) {
    cli_host_t host = {0};

    char *bootstrap = build_bootstrap(NULL, 0, strict_env_allow());
    if (!bootstrap) {
        /* Same as run_code: the OOM diagnostic was already printed by
         * build_bootstrap, no silent degradation */
        return 1;
    }
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = bootstrap;
    apply_worker_backend(&cfg);
    apply_control_plane(&cfg);
    apply_random_seed(&cfg);
    apply_gc_safety_net(&cfg);
    apply_strict_mode(&cfg);

    qz_t *rt = qz_create(&cfg);
    free(bootstrap);
    if (!rt) {
        fprintf(stderr, "qzjs: runtime init failed\n");
        return 1;
    }
    apply_ca_bundle(rt);
    printf("%s (WinterTC runtime) — type JS, Ctrl-D to exit\n",
           QZ_CLI_VERSION);
    fflush(stdout);

    char line[8192];
    int exit_code = 0;
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\n")] = 0;
        if (!line[0]) {
            continue;
        }

        __atomic_store_n(&host.done, 0, __ATOMIC_RELEASE);
        char *escaped = json_escape(line);
        if (!escaped) {
            fprintf(stderr, "qzjs: out of memory\n");
            exit_code = 1;
            continue;
        }
        /* Allocate by the actual escaped length plus the fixed envelope
         * overhead (the old strlen*2+64 could overflow, and the old inline
         * json_escape return value was never freed — a leak). */
        size_t cmd_cap = strlen(escaped) + 64;
        char *cmd = malloc(cmd_cap);
        if (!cmd) {
            free(escaped);
            fprintf(stderr, "qzjs: out of memory\n");
            exit_code = 1;
            continue;
        }
        int wrote = snprintf(cmd, cmd_cap, "{\"cmd\":\"eval\",\"code\":%s}",
                             escaped);
        free(escaped);
        if (wrote < 0 || (size_t)wrote >= cmd_cap) {
            free(cmd);
            fprintf(stderr, "qzjs: out of memory\n");
            exit_code = 1;
            continue;
        }
        /* A failed post must be reported: cli_wait_done is unbounded, and
         * waiting after a failure is a hang. */
        if (qz_post_message(rt, cmd, strlen(cmd)) != 0) {
            free(cmd);
            fprintf(stderr, "qzjs: failed to post command to runtime\n");
            exit_code = 1;
            continue;
        }
        free(cmd);
        cli_wait_done(rt, &host);

        printf("%s\n", host.result);
        fflush(stdout);
        if (host.exit_code) {
            exit_code = 1;
        }
        /* Sweep each round: console/async echoes that arrive while fgets is
         * blocked are not part of the stdin wait, so drain once here (fd
         * cleanup included, so a stale count does not make the next poll spin). */
        cli_drain_mbox(rt, &host, NULL);
    }
    printf("\n");

    qz_destroy(rt);
    return exit_code;
}

/* ── --compile: compile JS source into a bytecode file (the CLI form of
 * qz_compile) ──
 * The produced file runs via --bytecode. WARNING: bytecode is tightly bound to
 * this qzjs build and is not guaranteed loadable across versions (the runtime
 * rejects it explicitly); distribute source and recompile in the deployment
 * environment. */
static int compile_to_file(const char *in_path, const char *out_path) {
    FILE *f = fopen(in_path, "rb");
    if (!f) { fprintf(stderr, "qzjs: cannot open '%s'\n", in_path); return 1; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) { fprintf(stderr, "qzjs: cannot size '%s'\n", in_path); fclose(f); return 1; }
    char *src = malloc((size_t)sz);
    if (!src) { fprintf(stderr, "qzjs: out of memory\n"); fclose(f); return 1; }
    if (fread(src, 1, (size_t)sz, f) != (size_t)sz) {
        fprintf(stderr, "qzjs: read error '%s'\n", in_path);
        fclose(f); free(src); return 1;
    }
    fclose(f);

    char *err = NULL;
    uint8_t *bc = NULL;
    size_t bc_len = 0;
    int rc = qz_compile(src, (size_t)sz, in_path, &bc, &bc_len, &err);
    free(src);
    if (rc != 0) {
        fprintf(stderr, "qzjs: compile failed: %s\n", err ? err : "?");
        free(err);
        return 1;
    }

    char defout[strlen(in_path) + 8];
    if (!out_path) {
        snprintf(defout, sizeof defout, "%s.bc", in_path);
        out_path = defout;
    }
    FILE *o = fopen(out_path, "wb");
    if (!o) { fprintf(stderr, "qzjs: cannot write '%s'\n", out_path); free(bc); return 1; }
    if (fwrite(bc, 1, bc_len, o) != bc_len) {
        fprintf(stderr, "qzjs: write error '%s'\n", out_path);
        fclose(o); free(bc); return 1;
    }
    fclose(o);
    free(bc);
    printf("%s\n", out_path);
    return 0;
}

/* ── --bytecode: run precompiled bytecode. Goes through the same bootstrap as
 * script mode (keeping arguments/env/onmessage); the bytecode runs as the
 * initial program and eval messages remain available. */
static int run_bytecode(const char *bc_path, const char *const *args, int nargs) {
    FILE *f = fopen(bc_path, "rb");
    if (!f) { fprintf(stderr, "qzjs: cannot open '%s'\n", bc_path); return 1; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) { fprintf(stderr, "qzjs: cannot size '%s'\n", bc_path); fclose(f); return 1; }
    if (sz == 0) { fprintf(stderr, "qzjs: '%s' is empty (not bytecode)\n", bc_path); fclose(f); return 1; }
    uint8_t *bc = malloc((size_t)sz);
    if (fread(bc, 1, (size_t)sz, f) != (size_t)sz) {
        fprintf(stderr, "qzjs: read error '%s'\n", bc_path);
        fclose(f); free(bc); return 1;
    }
    fclose(f);

    cli_host_t host = {0};
    char *bootstrap = build_bootstrap(args, nargs, strict_env_allow());
    if (!bootstrap) { free(bc); return 1; }
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = bootstrap;
    cfg.initial_bytecode = bc;
    cfg.initial_bytecode_len = (size_t)sz;
    apply_worker_backend(&cfg);
    apply_control_plane(&cfg);
    apply_random_seed(&cfg);
    apply_gc_safety_net(&cfg);
    apply_strict_mode(&cfg);

    qz_t *rt = qz_create(&cfg);
    free(bootstrap);
    if (!rt) {
        fprintf(stderr, "qzjs: bytecode error or runtime init failed\n");
        free(bc);
        return 1;
    }
    apply_ca_bundle(rt);
    qz_wait_idle(rt);   /* library threads self-drive; crash/echo frames enter the mailbox */
    cli_drain_mbox(rt, &host, NULL);   /* final drain: bootstrap console output is consumed here */
    int exit_code = host.exit_code;
    if (exit_code && !host.reported) fprintf(stderr, "%s\n", host.result);
    free(bc);
    qz_free(rt);
    return exit_code;
}

int cli_main(int argc, char **argv) {
    /* A write to an already-closed peer by an HTTP/TCP server triggers
     * SIGPIPE (which kills the process by default, so a dropped connection
     * under a wrk load test crashes it). libuv does not ignore it; the host
     * must ignore it explicitly. */
    signal(SIGPIPE, SIG_IGN);
#ifdef QZ_USE_MOCK_LIBUV
    /* This binary is a mock-libuv build (a -DQZ_BUILD_TESTS=ON artifact). The
     * tcp/fs parts of mock_libuv are stubs: uv_tcp_connect returns success
     * synchronously without a real socket, and uv_read_start waits for a
     * pre-registered canned response — never completing without one. So
     * fetch / TCP / fs will **silently hang** with no error at all.
     *
     * This binary exists only for gtest linking and running pure-compute
     * scripts locally (-e 'console.log(...)' and the like); real I/O /
     * process / DAP paths through the ISOLATED subprocess do not work. To run
     * e2e or any network/process scenario, build with QZ_BUILD_TESTS=OFF (see
     * the qz_cli comment in CMakeLists and the CI e2e job).
     *
     * It speaks up so nobody again runs fetch on it while debugging a TLS
     * issue (this round's #9 was fooled by it: proxy e2e all failed, assumed
     * certificates, when in fact this binary has no network capability). */
    fprintf(stderr, "qzjs: NOTE: this is a mock-libuv build "
                    "(QZ_BUILD_TESTS=ON); network/process/ISOLATED features "
                    "are stubbed and will silently hang. For real I/O use a "
                    "QZ_BUILD_TESTS=OFF build.\n");
#endif
    /* parse -h/-v and -e; the first non-flag argument is the script path; the rest are script args */
    const char *script_path = NULL;
    int script_index = 0;    /* argv index where script args start */
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            usage(stdout);
            return 0;
        }
        if (!strncmp(argv[i], "--seed=", 7)) {
            g_random_seed = strtoull(argv[i] + 7, NULL, 10);
            continue;
        }
        if (!strncmp(argv[i], "--gc-threshold=", 15)) {
            g_gc_threshold = (size_t)strtoull(argv[i] + 15, NULL, 10);
            continue;
        }
        if (!strncmp(argv[i], "--control-plane=", 16)) {
            const char *v = argv[i] + 16;
            if (!strcmp(v, "off")) g_control_plane = QZ_CONTROL_OFF;
            else if (!strcmp(v, "in-proc")) g_control_plane = QZ_CONTROL_IN_PROC;
            else if (!strcmp(v, "local")) g_control_plane = QZ_CONTROL_LOCAL;
            else { usage(stderr); return 2; }
            continue;
        }
        if (!strncmp(argv[i], "--control-pipe=", 15)) {
            g_control_pipe = argv[i] + 15;
            continue;
        }
        if (!strncmp(argv[i], "--strict-sandbox=", 17)) {
            g_strict_root = argv[i] + 17;
            if (!*g_strict_root) { usage(stderr); return 2; }
            continue;
        }
        if (!strcmp(argv[i], "--ca")) {
            if (i + 1 >= argc) { usage(stderr); return 2; }
            g_ca_file = argv[i + 1];
            /* Same mechanism as QZ_STRICT_SANDBOX: under ISOLATED, JS runs in
             * a spawned qzjs-rt subprocess, and the parent's rt->ca_pem cannot
             * be passed in. setenv must complete before qz_create (which execs
             * the subprocess internally). */
            setenv("QZ_CA_FILE", g_ca_file, 1);
            i++;
            continue;
        }
        if (!strcmp(argv[i], "--bytecode")) {
            if (i + 1 >= argc) { usage(stderr); return 2; }
            return run_bytecode(argv[i + 1],
                                (const char *const *)argv + i + 2, argc - i - 2);
        }
        if (!strcmp(argv[i], "--compile")) {
            if (i + 1 >= argc) { usage(stderr); return 2; }
            const char *out = NULL;
            if (i + 3 < argc && !strcmp(argv[i + 2], "-o")) out = argv[i + 3];
            else if (i + 3 <= argc && !strcmp(argv[i + 2], "-o") && i + 3 >= argc) { usage(stderr); return 2; }
            return compile_to_file(argv[i + 1], out);
        }
        if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--version")) {
            printf("%s\n", QZ_CLI_VERSION);
            return 0;
        }
        if (!strcmp(argv[i], "-e") || !strcmp(argv[i], "--eval")) {
            if (i + 1 >= argc) { usage(stderr); return 2; }
            /* -e mode: eval the code; remaining args become script args.
             * file=NULL: no source file, so the engine names it "<input>"
             * (same as the old version). */
            return run_code(argv[i + 1], NULL,
                            (const char *const *)argv + i + 2, argc - i - 2);
        }
        /* unknown flag */
        if (argv[i][0] == '-') { usage(stderr); return 2; }
        script_path = argv[i];
        script_index = i + 1;
        break;
    }

    if (script_path) {
        /* ── script mode ── */
        FILE *f = fopen(script_path, "rb");
        if (!f) { fprintf(stderr, "qzjs: cannot open '%s'\n", script_path); return 1; }
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (sz < 0) {
            /* ftell failed (e.g. a pipe / non-regular file) — sz=-1 becomes
             * SIZE_MAX as size_t, so malloc would allocate a huge buffer and
             * fread would crash. */
            fprintf(stderr, "qzjs: cannot size '%s'\n", script_path);
            fclose(f);
            return 1;
        }
        char *code = malloc((size_t)sz + 1);
        if (!code) {
            fprintf(stderr, "qzjs: out of memory\n");
            fclose(f);
            return 1;
        }
        if (fread(code, 1, (size_t)sz, f) != (size_t)sz) {
            fprintf(stderr, "qzjs: read error\n");
            fclose(f);
            free(code);
            return 1;
        }
        code[sz] = 0;
        fclose(f);
        /* file = script_path: name this eval by the path the caller gave
         * (see run_code) */
        int rc = run_code(code, script_path,
                          (const char *const *)argv + script_index, argc - script_index);
        free(code);
        return rc;
    }

    /* Task 6: REPL (when no args) */
    return repl_loop();
}
