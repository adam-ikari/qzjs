/*
 * qzjs CLI — standalone WinterTC runtime
 * 用法: qzjs [options] [script.js [args...]] | qzjs -e 'code'
 *       qzjs（无参数）→ REPL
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

/* 版本号单一来源 = CMakeLists 的 project(... VERSION ...)，经编译期宏注入。
 * cmake 构建下 qz_cli 与 qzjs 两个 target 都会注入 QZ_VERSION（qzjs 库的
 * PRIVATE 宏到不了本文件——它编在可执行 target 里）。
 *
 * 宏缺失 = 手工 cc 构建。**不给字面量 fallback**：旧版这里硬编码 "0.2.0"，
 * 真源升到 0.3.0 后 --version 仍报 0.2.0，构建系统毫无察觉——正是「版本号
 * 单一来源」要防的那种静默漂移。宁可让手工构建者看到明确的缺宏错误。 */
#ifndef QZ_VERSION
#error "QZ_VERSION 未定义：请用 CMake 构建（project(VERSION) 是唯一真源）。手工构建请显式 -DQZ_VERSION=\"x.y.z\"。"
#endif
#define QZ_CLI_VERSION "qzjs " QZ_VERSION

/* M-P7：CLI 是零 libuv 的纯 poll 宿主——不调任何 uv API，出站消息经
 * qz_recv_message 邮箱消费（两个进程模型同一姿势）。qzjs 库自管线程与
 * loop，CLI 只等自己的邮箱 fd。 */

/* CTL-2：控制面档位 / 端点路径（--control-plane / --control-pipe，main 解析、
 * run_code 应用到 qz_config_t）。-1 = 缺省（OFF）。 */
static int g_control_plane = -1;
static const char *g_control_pipe = NULL;
/* 确定性随机源（--seed=N）：!=0 时 runtime 的 context 以它作初始 random_state
 * → Math.random() 与对象属性枚举序逐次可复现（qz_config_t.random_seed）。 */
static uint64_t g_random_seed = 0;
/* strict 模式（--strict-sandbox=PATH）：安全跑第三方/不可信代码。gz_fs 限根、
 * processSpawn 仅 qzjs-rt、env 白名单。env 白名单默认 {PATH,HOME,LANG}，
 * QZ_STRICT_ENV 环境变量可逗号分隔覆盖。 */
static const char *g_strict_root = NULL;
static char **g_strict_env_allow = NULL;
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
        "                      default PATH,HOME,LANG). Use for untrusted scripts.\n"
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
    int reported;       /* main thread: exit_code/result 已打印过（防 wait_idle 崩溃上报重复） */
    char result[8192];  /* eval result: the "v" value (ok) or "e" message (error), decoded */
} cli_host_t;

/* Extract the JSON string literal at *s (which starts with a double quote)
 * into out, decoding escapes (\", \\, \n, \r, \t, \uXXXX). Returns the
 * decoded length, or -1 on malformed input. Used to pull the v/e fields out
 * of the {"ok":...,"v":...,"e":...} eval envelope for the REPL.
 *
 * 为何留在 CLI（不引 cJSON、不走 JS_ParseJSON）：cli.c 刻意
 * 只 include 公共头 qzjs/qzjs.h，是 libqzjs 的 dogfood 宿主（引擎内部
 * API 与库内部依赖均不可见）；邮箱消费在宿主自己的等待循环里，不在引擎内。
 * 裁决：docs/architecture/c-js-layering.md §6.6。 */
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

/* 邮箱消费（M-P7）：宿主从 qz_recv_message 取出的 JSON 在此解码。
 * CLI receives eval results.
 * json: {"ok":true,"v":"..."} or {"ok":false,"e":"..."}.
 * Decodes the v/e payload into host->result for printing by the caller
 * (script mode prints errors to stderr; the REPL prints every result). */
static void cli_consume_msg(cli_host_t *h, const char *json, size_t len) {
    if (!h) return;
    /* 精确判断：信封由 JSON.stringify 生成，无空格，恒以 {"ok":true 或
     * {"ok":false 开头。不能用 strstr 子串匹配 —— 错误消息/成功值的正文里
     * 可能含 "ok":false 字样导致误判。
     * M-P4 §9.3：主RT 意外退出时邮箱收 {"type":"error","error":<msg>}
     * （rt_host.c 崩溃检测）——同样精确前缀判定，如实上抛（打印 + 退出码 1），
     * 与 bad-json 路径（qz_dispatch_message）同形。 */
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

/* ── 邮箱消费协议（qzjs.h mailbox 段）：①排干 recv(0) → ②清 fd 计数至
 * EAGAIN → ③复核 recv(0)，有则回①，无方可 poll。done（可选谓词）命中即
 * 早退。返回 1 = done 命中。 */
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

/* 等 eval 回包（host.done）：排干 → poll 邮箱 fd → 复核，纯 poll 宿主，
 * 无 uv 依赖。 */
static int cli_done_flag(const cli_host_t *h) {
    return __atomic_load_n(&h->done, __ATOMIC_ACQUIRE);
}

static void cli_wait_done(qz_t *rt, cli_host_t *h) {
    for (;;) {
        if (cli_drain_mbox(rt, h, cli_done_flag)) return;
        int fd = qz_message_fd(rt);
        if (fd < 0) { sched_yield(); continue; }   /* 无 fd 退化：轮询 */
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int rc = poll(&pfd, 1, 50);                /* 短 tick：done 也可由外部置位 */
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
 *   file 是这段 code 的来源文件。带 file 时走 nativeEvalScript，让引擎用真实
 *   路径命名这次求值——栈帧与断点都按 JS_Eval 的源名精确匹配（qz_debug.h），
 *   少了它按真实路径设的断点永远不命中。没 file（-e / REPL）维持 (0, eval)。
 * ARGS_JSON / ENV_JSON are substituted at runtime by build_bootstrap(). */
static const char *kCliBootstrap =
    "globalThis.arguments = %s;\n"
    "globalThis.env = %s;\n"
    "globalThis.onmessage = function (e) {\n"
    "  var d = e.data;\n"
    "  if (d && d.cmd === 'eval') {\n"
    "    try {\n"
    "      var nat = typeof __native__ !== 'undefined' ? __native__ : null;\n"
    "      var r = d.file && nat && nat.nativeEvalScript\n"
    "        ? nat.nativeEvalScript(d.code, d.file) : (0, eval)(d.code);\n"
    // 异步 IIFE 的迟到 rejection 不会回到 eval 信封：挂一个拒绝处理，转成错误帧，
    // CLI 末次排干时据此退出码 1（引擎不派发 unhandledrejection，只能在这里接）。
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
 * 留在 C 的原因：调用点 build_bootstrap/run_code/repl 在 qz_create 之前
 * 构造 bootstrap——此刻引擎尚不存在（循环依赖），JS.stringify 不可用；
 * 且 CLI 是不摸引擎内部 API 的 dogfood 宿主——cJSON 是 libqzjs 的内部
 * 依赖（不出公共接口），示例宿主不引它（见 json_unescape 注释、§6.6）。 */
static char *json_escape(const char *s) {
    size_t n = strlen(s) * 6 + 3;
    char *out = malloc(n);
    if (!out) {
        /* 诊断自带定位与上下文：哪个能力、期望 vs 实际 */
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
            /* strict 白名单：KEY 不在允许列表就跳过。strict 但白名单为空
             * （{NULL}）→ globalThis.env 拿到 {}，一个变量都不泄。 */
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
            /* 带上下文：点名是哪个环境变量、在什么阶段失败 */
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
        /* snprintf(NULL, ...) 是 UB —— 必须在解引用前挡住 */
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

/* shared execution path: create runtime → eval code → wait for result（邮箱
 * 消费）→ wait_idle → 排干打印 → free. M-P7：CLI 是零 libuv 纯 poll 宿主，
 * host 状态本地持有（无回调、无 runtime_data）。 */
/* e2e/test hook: QZ_WORKER_BACKEND=process|thread 覆盖 worker 后端（缺省随编译
 * 模型：ISOLATED 编译 = PROCESS，THREAD 编译 = THREAD）。THREAD 覆盖用于 §1.5
 * 双后端 parity：同一脚本两后端跑一遍，stdout 逐行比对。 */
static void apply_worker_backend(qz_config_t *cfg) {
    const char *wb = getenv("QZ_WORKER_BACKEND");
    if (!wb) return;
    if (strcmp(wb, "process") == 0)
        cfg->worker_backend = QZ_WORKER_BACKEND_PROCESS;
    else if (strcmp(wb, "thread") == 0)
        cfg->worker_backend = QZ_WORKER_BACKEND_THREAD;
}

/* CTL-2：把 main 解析到的 --control-plane/--control-pipe 应用到配置。
 * LOCAL 档让 runtime 暴露本地端点（ISOLATED 下由主RT 监听）。 */
static void apply_control_plane(qz_config_t *cfg) {
    if (g_control_plane >= 0) cfg->control_plane = g_control_plane;
    cfg->control_pipe_path = g_control_pipe;
}

/* 确定性随机（--seed=N → qz_config_t.random_seed）。0 = 时钟播种（缺省）。 */
static void apply_random_seed(qz_config_t *cfg) {
    if (g_random_seed) cfg->random_seed = g_random_seed;
}

/* 阈值 GC 安全网（--gc-threshold=N → qz_config_t.gc_threshold）。
 *
 * 库默认 gc_threshold == 0 = 关掉引擎的隐式 GC（确定性内存的默认，见
 * qzjs.h）：回收只发生在宿主显式驱动的点。但 CLI 是长跑宿主（server /
 * REPL），它从不调用 qz_gc()，于是引用环只会累积：实测 5 万次空 pipeTo
 * 后堆 235MB，强跑一次 GC 全部可回收（→1.1MB）——不是真泄漏，是缺回收点。
 * CLI 默认启用阈值 GC 作安全网（引擎在分配压力处回收，阈值随存活集 ×1.5
 * 自适应）；嵌入方仍保持库默认。--gc-threshold=0 显式关掉，恢复确定性。 */
static size_t g_gc_threshold = 16 * 1024 * 1024;
static void apply_gc_safety_net(qz_config_t *cfg) {
    cfg->gc_threshold = g_gc_threshold;
}

/* strict 模式应用（--strict-sandbox 解析于 main，run_code 应用到 config）。
 * env 白名单：QZ_STRICT_ENV 逗号分隔覆盖缺省 {PATH,HOME,LANG}。 */
static const char *const *strict_env_allow(void) {
    if (!g_strict_root) return NULL;              /* 非 strict = NULL（全量注入）*/
    if (g_strict_env_allow)                        /* 幂等：run_code/repl/bytecode 共用 */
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

/* strict 模式应用（--strict-sandbox 解析于 main，各入口应用到 config）。 */
static void apply_strict_mode(qz_config_t *cfg) {
    if (!g_strict_root) return;
    cfg->strict_mode = 1;
    cfg->sandbox_root = g_strict_root;
    cfg->env_allowlist = strict_env_allow();
    /* ISOLATED 下 JS 跑在 qzjs-rt 子进程（exec 自己重建 rt，不继承父 cfg）——
     * 经环境变量传递，子进程 rt_main.c 启动时读回。exec 保留 environ。 */
    setenv("QZ_STRICT_SANDBOX", g_strict_root, 1);
    const char *spec = getenv("QZ_STRICT_ENV");
    setenv("QZ_STRICT_ENV", spec && *spec ? spec : "PATH,HOME,LANG", 1);
}

/* file: 这段 code 的来源路径（script 模式 = argv 里的脚本路径；-e / REPL 传
 * NULL）。它作为 eval 通道的 "file" 字段送进运行时，引擎用它命名这次求值，
 * 栈帧 / Error().stack / 调试器断点才认得真实文件（否则全是 "<input>"）。 */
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
    /* strict 下 env 白名单非 NULL（可能为空表 {NULL} → 注入 {}）；非 strict 传
     * NULL → build_bootstrap 保留现状的全量 environ 注入。 */
    const char *const *env_allow =
        cfg.strict_mode ? (cfg.env_allowlist ? cfg.env_allowlist
                                             : (const char *const[]){NULL})
                        : NULL;
    char *bootstrap = build_bootstrap(args, nargs, env_allow);
    if (!bootstrap) {
        /* build_bootstrap 已打印带上下文的 OOM 诊断；这里只需失败退出，
         * 不能静默降级成"没有 arguments/env/onmessage 的 bootstrap"。 */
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
    /* json_escape 上界 strlen*6+3，故按 cmd_json/file_json 实际长度 + 固定信封
     * 开销分配（原 strlen*2+64 会溢出）。snprintf 检查返回值防截断。 */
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
        /* 投递失败必须说出来：cli_wait_done 是无上限的 for(;;)，等一个永远不会
         * 到的回执就是挂死。而且失败原因只有 OOM / 长度溢出——两者都意味着
         * 内存已经紧张到宿主该知道了。 */
        free(cmd);
        fprintf(stderr, "qzjs: failed to post command to runtime\n");
        qz_wait_idle(rt);
        qz_free(rt);
        return 1;
    }
    free(cmd);

    /* 等 eval 回包：排干邮箱 → poll 唤醒 fd → 复核（消费协议）。 */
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
     * M-P4 §9.3：主RT 在此期间崩溃（kill -9 / 段错误）→ 错误帧入邮箱
     * （rt_host.c，wait_idle 返回时必已就位）——此刻末次排干补报（脚本自身
     * 错误已在上面打过，reported 去重），退出码取最终值（非零，宿主感知崩溃）。 */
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
        /* 同 run_code：OOM 诊断已由 build_bootstrap 打出，不静默降级 */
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
        /* 按转义后实际长度 + 固定信封开销分配（原 strlen*2+64 溢出，
         * 且原内联 json_escape 的返回值从未释放 —— 泄漏）。 */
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
        /* 投递失败必须说出来：cli_wait_done 无上限，失败后继续等就是挂死。 */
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
        /* 每轮清扫：fgets 阻塞期间到达的 console/异步回声不进 stdin 等待，
         * 此处排干一次（含 fd 清理，防计数滞留让下轮 poll 空转）。 */
        cli_drain_mbox(rt, &host, NULL);
    }
    printf("\n");

    qz_destroy(rt);
    return exit_code;
}

/* ── --compile：把 JS 源码编译为字节码文件（qz_compile 的 CLI 形态）──
 * 产出文件经 --bytecode 运行。⚠ 字节码与本次 qzjs 构建强绑定，跨版本不保证
 * 可加载（运行时会显式拒绝）；分发请带源码，部署环境重编译。 */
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

/* ── --bytecode：运行预编译字节码。与 script 模式同走 bootstrap（保留
 * arguments/env/onmessage），字节码作为初始程序执行、eval 消息仍可用。 */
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
    qz_wait_idle(rt);   /* 库线程自驱动；崩溃/回声帧入邮箱 */
    cli_drain_mbox(rt, &host, NULL);   /* 末次排干：bootstrap console 输出在此消费 */
    int exit_code = host.exit_code;
    if (exit_code && !host.reported) fprintf(stderr, "%s\n", host.result);
    free(bc);
    qz_free(rt);
    return exit_code;
}

int cli_main(int argc, char **argv) {
    /* HTTP/TCP 服务写已关闭的对端连接会触发 SIGPIPE(默认杀进程,
     * wrk 压测中断连即崩)。libuv 不忽略它;宿主必须显式忽略。 */
    signal(SIGPIPE, SIG_IGN);
#ifdef QZ_USE_MOCK_LIBUV
    /* 本二进制是 mock-libuv 构建（-DQZ_BUILD_TESTS=ON 产物）。mock_libuv 的
     * tcp/fs 是桩：uv_tcp_connect 同步返回成功但没有真实套接字，uv_read_start
     * 等待预注册的 canned 响应——没有就永不完成。于是 fetch / TCP / fs 会
     * **静默挂起**，无任何报错。
     *
     * 这个二进制只供 gtest 链接与本地跑纯计算脚本（-e 'console.log(...)' 之类）
     * 用；真实 I/O / 进程 / DAP 走 ISOLATED 子进程的路径都不工作。要跑 e2e
     * 或任何网络/进程场景，用 QZ_BUILD_TESTS=OFF 构建（见 CMakeLists 的
     * qz_cli 那段注释与 CI 的 e2e job）。
     *
     * 出声是为了不再有人拿它跑 fetch 当 TLS 问题排查（本轮 #9 就被它骗过：
     * proxy e2e 全挂，以为是证书，实际是这台二进制没有网络能力）。 */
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
            /* 与 QZ_STRICT_SANDBOX 同一机制：ISOLATED 下 JS 跑在 spawn 出的
             * qzjs-rt 子进程里，父进程 rt->ca_pem 传不过去。setenv 必须在
             * qz_create（内部 exec 子进程）之前完成。 */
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
             * file=NULL：没有来源文件，引擎按 "<input>" 命名（与旧版一致）。 */
            return run_code(argv[i + 1], NULL,
                            (const char *const *)argv + i + 2, argc - i - 2);
        }
        /* 未知 flag */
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
            /* ftell 失败（如管道/非普通文件）—— sz=-1 转 size_t 后为
             * SIZE_MAX，malloc 巨大缓冲并 fread 崩溃。 */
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
        /* file = script_path：按调用方给的路径命名这次 eval（见 run_code） */
        int rc = run_code(code, script_path,
                          (const char *const *)argv + script_index, argc - script_index);
        free(code);
        return rc;
    }

    /* Task 6: REPL (when no args) */
    return repl_loop();
}
