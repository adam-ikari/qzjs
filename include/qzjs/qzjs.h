#ifndef QZ_H
#define QZ_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct qz_t qz_t;

/* ABI version: bumped by 1 when the layout of qz_config_t or the semantics of the
 * public API change. Hosts should call qz_abi_version() at startup and compare it
 * with this macro -- a mismatch means the header and the library are not the same
 * version and the host must be recompiled. qz_config_t crosses the library boundary
 * by value (qz_create copies the whole struct), so mixing versions would read past the
 * end of the host's struct on its stack; the abi_version gate turns that silent memory
 * unsafety into an explicit qz_create failure plus a diagnostic string. */
#define QZ_ABI_VERSION 6

/* Runtime ABI version on the library side. Hosts use it to check that "header at
 * compile time" and "library at runtime" are the same version -- with dynamic linking
 * this is the only way to catch an ABI mismatch early (otherwise the symptoms are
 * random out-of-bounds reads or silently ignored config). */
uint32_t qz_abi_version(void);


/* ================================================================
 * qzjs configuration
 * ================================================================ */

typedef struct qz_config_s {
    /* Struct size; the host must set sizeof(qz_config_t). Together with abi_version
     * this forms the version gate: qz_create validates both before copying the whole
     * struct into rt->config, and rejects if either is missing or mismatched (new
     * fields are only appended at the end, so at the same abi this value equals the
     * library's sizeof). */
    uint32_t struct_size;
    uint32_t abi_version;           /* must == QZ_ABI_VERSION */
    /* Evaluated on the qzjs thread when the main context starts; a thrown exception →
     * qz_create returns NULL. Choose one of initial_script (inline JS) or
     * initial_script_path (file, takes priority); initial_bytecode stacks independently
     * -- when both are set, the script runs first and then the bytecode (a host can
     * install bootstrap with the script, then run a precompiled main program). The
     * bytecode is produced by qz_compile (or qjsc -b from the same build); it is
     * tightly bound to the engine version and not guaranteed to load across qzjs
     * versions. Each buffer must stay valid until qz_create returns (they are copied
     * internally). */
    const char *initial_script;
    const char *initial_script_path;
    const uint8_t *initial_bytecode;
    size_t         initial_bytecode_len;
    int  debug;                      /* keeps DAP bit semantics */
    /* Three control-plane levels (CTL-0/CTL-2): OFF (default, qz_control always -1)/
     * IN_PROC (in-process host-thread commands)/ LOCAL (IN_PROC + a local uv_pipe
     * endpoint). See the control-plane design draft in git history §4.1. */
    int control_plane;               /* qz_control_plane_t value */
    /* LOCAL endpoint path (AF_UNIX). NULL → default /tmp/qzjs-<pid>-<n>.ctl.
     * Endpoint file mode 0600; connectors verify uid via SO_PEERCRED (§2.3 / §4.2). */
    const char *control_pipe_path;
    /* Worker execution backend (M-P1/M-P2 multi-process model §1.4). The meaning of the
     * values is conditional on the compilation model (QZ_PROCESS_MODEL) -- see the
     * qz_worker_backend_t comment below. Per-rt granularity: all workers of one qz_t
     * use the same backend. In M-P1 the default is THREAD; from M-P2 on, ISOLATED
     * builds default to PROCESS (the compilation model drives the default, §1.4). */
    int worker_backend;              /* qz_worker_backend_t value */
    /* ── Strict mode: run third-party/untrusted JS safely ──
     * An engine-level mechanism (not part of the policy-level setting system -- see
     * brain/pages/strict-mode-sandbox.md). With strict_mode=1 it closes three host-
     * compromise holes: fs restricted to a root, processSpawn limited to qzjs-rt, and
     * an env allowlist. Off = everything open as today (trusted-scenario compatible).
     * Configured once at qz_create; cannot be downgraded at runtime (so JS cannot turn
     * it off).
     *
     * sandbox_root: under strict, the absolute root fs is restricted to. Every fs path,
     * after realpath resolution, must be under this prefix; relative paths resolve
     * against root; symlink escapes are rejected.
     * NULL + strict → all fs operations rejected.
     *
     * env_allowlist: under strict, the allowlist injected into globalThis.env
     * (NULL-terminated array of env variable names, e.g. {"PATH","HOME",NULL}).
     * NULL + strict → no env injected.
     * Outside strict mode this field is ignored (today the full environ is injected). */
    int strict_mode;                 /* 0 = off (default) | 1 = on */
    const char *sandbox_root;        /* legacy root (kept for compatibility; fs uses fs_allowlist) */
    const char *const *env_allowlist;
    /* ── GC policy (deterministic memory, constraint ③ in
     * brain/pages/qzvm-qzjs-layering.md) ──
     * Engine reclamation = reference counting (freed immediately at refcount 0,
     * deterministic) + cycle collection (reference cycles can only be collected by
     * mark-sweep). Default (gc_threshold == 0): **threshold-driven implicit GC is
     * off** -- reclamation happens only at deterministic points (qz_gc() / the
     * control-plane "gc" op), so cycles are never collected nondeterministically at an
     * arbitrary allocation point. Cost: cycles accumulate unless the host drives
     * collection explicitly.
     * gc_threshold > 0: restore the engine's threshold-based automatic GC as a safety
     * net (long-running scenarios where the host does not drive collection) -- at the
     * cost of nondeterministic timing (triggered by memory pressure).
     * Incremental semantics are the same as quickjs (after a trigger the threshold =
     * current usage × 1.5), not an absolute cap; for a **hard cap** use memory_limit
     * (below). */
    size_t gc_threshold;
    /* ── Random source seed (deterministic execution, constraint ③ in
     * brain/pages/qzvm-qzjs-layering.md) ──
     * The engine's `ctx->random_state` is seeded from the clock by default
     * (`js__gettimeofday_us()`), and `hash_seed` derives from it → `Math.random()`
     * and **Map/Set iteration order** differ run to run, breaking "same input →
     * bit-identical output".
     * random_seed != 0: every context of the runtime starts with this value as
     * initial random_state (via the engine patch `JS_SetRandomSeed`; contexts in one
     * runtime start from the same seed and advance independently with use).
     * random_seed == 0 (default): keep the engine's clock seeding (nondeterministic,
     * backward compatible).
     * Must take effect before contexts are created -- qz_create calls
     * JS_SetRandomSeed in qz_runtime_init before context creation. */
    uint64_t random_seed;
    /* ── Hard heap cap (deterministic memory + resource limits, constraint ③) ──
     * Passes through the engine's `JS_SetMemoryLimit`: a **hard cap** -- when an
     * allocation would push the heap above it, the engine fails the allocation
     * instead of running a threshold GC → `InternalError: out of memory`
     * (`JS_ThrowInternalError`). **This is a quickjs-ng uncatchable error**
     * (`is_uncatchable_error`, same class as stack overflow): a script's own
     * try/catch **cannot** catch it, and the exception passes straight through to
     * the embedder that called eval. Orthogonal to gc_threshold's "lazy trigger
     * point".
     *
     * memory_limit == 0 (default): unlimited (engine default).
     * memory_limit > 0: heap byte cap. Hosts use it to turn "untrusted JS blows
     *   up the process" into a predictable failure point, or to pin the memory
     *   envelope during deterministic replay.
     * As with gc_threshold, this is **relative to the engine's heap accounting**
     * (malloc usage + MALLOC_OVERHEAD), not RSS.
     * The check happens in the runtime's malloc_state (`js_malloc_rt`/`js_calloc_rt`/
     * `js_realloc_rt` on every path, not per-context), so setting it before the first
     * allocation suffices; qz_runtime_init wires it before contexts are created.
     *
     * ⚠ Observability after the limit is hit: the engine throws an uncatchable
     * error that JS cannot catch. qzjs inbound message dispatch
     * (`qz_dispatch_message`) checks for an exception after `JS_Call`: if
     * `__qz_dispatch__` throws (including OOM passing through try/catch), it
     * delivers an `{"type":"error","error":"dispatch-failed","detail":...}` error
     * frame to the host mailbox; if that also fails (envelope object cannot be
     * built), it falls back to a static `{"type":"error","error":"out-of-memory"}`
     * frame. So when an eval triggered via `qz_post_message` exceeds the limit, the
     * host receives an error frame instead of a silent timeout. Hosts using this
     * field should still prepare their own timeout fallback (error frames are
     * best-effort; even the static frame can be lost under extreme double OOM). */
    size_t memory_limit;
    /* Whether non-main contexts also run the host's initial_bytecode.
     *   0 (default) = today's behavior: only the main context runs host bytecode
     *     (the startup paths in thread.c / rt_main.c); child contexts created by
     *     `op:"context" new` / `qzContext.spawn` only get qzjs's own polyfills.
     *   1 = every **non-main** context, once fully built (polyfill + ext init done),
     *     evaluates rt->config.initial_bytecode again -- so the host can give every
     *     "fresh global environment per document" it creates its own bootstrap
     *     (e.g. a browser polyfill). A bytecode evaluation failure in a child context
     *     = context creation failure (rather than silently leaving an empty realm
     *     with no bootstrap that can only spew "xxx is not defined"). The main
     *     context (slot 0) is still evaluated by the startup path, and is skipped
     *     here so the same bytecode is not evaluated twice. */
    int per_context_bytecode;        /* 0 = main context only (default) | 1 = every context */
    /* ── Strict-mode fs whitelist ──
     * NULL-terminated list of absolute paths allowed under strict mode.
     * Each entry is either a file path (exact match) or an existing directory
     * (prefix match). Paths are realpath-normalized before comparison; relative
     * paths and ".." are rejected. NULL or an empty list denies all fs access.
     * First version uses one list for read and write. The host keeps the array
     * valid until qz_create() returns (copied internally). */
    const char *const *fs_allowlist;
    /* ── navigator.hardwareConcurrency snapshot ──
     * 0 = auto: read the host CPU count once at runtime creation (Linux
     * sysconf(_SC_NPROCESSORS_ONLN)); strict mode or failure falls back to 1.
     * >0 = host-provided value. Read-only from JS. */
    unsigned hardware_concurrency;
    /* ── Strict-mode network allowlist ──
     * Under strict_mode, all network access (outbound TCP/HTTP/WebSocket and
     * inbound listeners) is denied unless the target host:port matches an
     * entry. Entries are "host:port" strings:
     *   - port is an exact decimal 1..65535;
     *   - host is matched case-insensitively, either exactly (hostname or IP
     *     literal) or with a "*.suffix" entry matching subdomains only (not
     *     the bare suffix);
     *   - for outbound HTTP the URL's host and explicit/default port are used
     *     (http/ws default 80, https/wss default 443); for raw TCP the
     *     requested host/port are used; for listeners the bind host/port are
     *     used (default serve() host is 127.0.0.1).
     * NULL or an empty list denies all network in strict mode. Ignored outside
     * strict mode. The host keeps the array valid until qz_create() returns
     * (copied internally). */
    const char *const *net_allowlist;
} qz_config_t;

/* Initialize the ABI-gated fields (struct_size / abi_version) and zero the rest of
 * qz_config_t. The standard starting point for building a host config:

     qz_config_t cfg;
     qz_config_init(&cfg);            // or qz_config_t cfg = QZ_CONFIG_INIT;
     cfg.initial_script = "...";
     qz_t *rt = qz_create(&cfg);

 * You may also zero-initialize with `= {0}` -- but then struct_size / abi_version are
 * 0 and qz_create rejects with ABI mismatch (intentionally: a forgotten version
 * declaration surfaces immediately during development instead of silently running
 * with an old layout). Use qz_config_init to avoid that trap. */
void qz_config_init(qz_config_t *cfg);

/* Convenience setters for common qz_config_t fields. They only assign fields;
 * pointed-to strings/arrays remain owned by the caller and must stay valid until
 * qz_create() returns (same lifetime contract as initial_script/env_allowlist). */
void qz_config_set_strict(qz_config_t *cfg, int strict_mode);
void qz_config_set_sandbox_root(qz_config_t *cfg, const char *root);
void qz_config_set_fs_allowlist(qz_config_t *cfg, const char *const *paths);
void qz_config_set_env_allowlist(qz_config_t *cfg, const char *const *names);
void qz_config_set_hardware_concurrency(qz_config_t *cfg, unsigned value);
void qz_config_set_net_allowlist(qz_config_t *cfg, const char *const *entries);

/* Compile JS source into a bytecode blob. A standalone function (no qz_t/runtime
 * needed).
 * Returns 0 on success and writes *out (malloc, release with free()) and *out_len;
 * returns -1 on failure, with *err (if non-NULL) a malloc'd error string (release with
 * free()). filename is only used for error locations (stack frames/messages), may be
 * NULL.
 *
 * ⚠ Compatibility: bytecode is tightly bound to this qzjs build (embedded engine
 * version, compile options) and is not guaranteed to load across qzjs versions or
 * builds -- on mismatch the runtime refuses explicitly with an error. Distribute
 * source and recompile in the deployment environment; ship bytecode directly only
 * in controlled deployments. */
int qz_compile(const char *source, size_t len, const char *filename,
               uint8_t **out, size_t *out_len, char **err);
typedef enum {
    QZ_CONTROL_OFF = 0,     /* default: control plane off */
    QZ_CONTROL_IN_PROC = 1, /* in-process commands (msgq path) */
    QZ_CONTROL_LOCAL = 2,   /* IN_PROC + uv_pipe local endpoint (CTL-2) */
} qz_control_plane_t;

/* Worker execution backend (value of qz_config_t.worker_backend).
 *
 * The numbers are conditional on the compilation model (§2.1 "C enum fields may be
 * conditionally compiled"), so a memset-zeroed config lands on each model's default
 * backend under both builds:
 *   ISOLATED build: 0 = PROCESS (default = separate process), 1 = THREAD (explicit fallback)
 *   THREAD build:   0 = THREAD (today's baseline), 1 = PROCESS (not enabled → evaluation error, §1.4)
 *   mock test build (QZ_USE_MOCK_LIBUV, no ipc backend): always ordered as THREAD
 * Iron rule: use only the symbolic constants, never hardcode 0/1. Consumers must see
 * the same QZ_PROCESS_MODEL_* macros as the library -- CMake builds pass them
 * automatically via target_compile_definitions(qzjs PUBLIC …). */
#if defined(QZ_PROCESS_MODEL_ISOLATED) && !defined(QZ_USE_MOCK_LIBUV)
typedef enum {
    QZ_WORKER_BACKEND_PROCESS = 0, /* build default: separate-process worker (M-P1 mechanism) */
    QZ_WORKER_BACKEND_THREAD  = 1, /* explicit fallback: real thread */
} qz_worker_backend_t;
#else
typedef enum {
    QZ_WORKER_BACKEND_THREAD  = 0, /* default: real thread (THREAD build / mock test build) */
    QZ_WORKER_BACKEND_PROCESS = 1, /* separate-process worker (not enabled in THREAD build → error) */
} qz_worker_backend_t;
#endif

/* ================================================================
 * Core API
 * ================================================================
 * Sovereignty principle: qzjs never executes host code -- the library calls no host
 * callbacks, and the public API has no function-pointer fields; all communication
 * between host and library goes through the "mailbox" (below) + inbound APIs. The
 * library fully manages its own threads and loop (ISOLATED = main RT subprocess +
 * host-side thread inside the library; THREAD = qzjs thread inside the library). The
 * host can embed qzjs into any event system (poll/epoll/select/its own thread model)
 * with no libuv linking obligation. */

/* Create qzjs. ISOLATED: spawn the main RT process → start the host-side thread
 * inside the library → block until the main RT's CONTROL{ready} (message frames that
 * arrived before ready are replayed into the mailbox before create returns, so the
 * host's first recv gets them). THREAD: start the internal qzjs thread and block until
 * it is ready; initial_script is evaluated on the JS thread, and a thrown exception
 * makes this return NULL. Returns NULL on failure.
 * rt is destroyed by the calling thread (qz_destroy, or qz_wait_idle + qz_free). */
qz_t *qz_create(const qz_config_t *config);

/* Graceful shutdown: forcibly terminate the main executor (ISOLATED = main RT process
 * + library host-side thread; THREAD = internal thread) → reap → free. Worst-case
 * blocking for ISOLATED = the three-tier termination budget if the main RT ignores
 * shutdown (≤2s, handled while frozen in the library thread; the calling thread only
 * waits for the reap). Unconsumed messages in the mailbox are released after
 * shutdown -- to read them, first drain with qz_recv_message(rt,NULL,NULL,0). */
void qz_destroy(qz_t *rt);

/* Thread-safe inbound message (callable from any thread). json is copied. Returns 0 on
 * success, -1 on failure. */
int qz_post_message(qz_t *rt, const char *json, size_t len);
/* Request "exit automatically when no async work is pending", and block until the main
 * executor exits (ISOLATED = qzjs-rt process + library host-side thread; THREAD =
 * internal thread). During the wait, outbound messages (including crash
 * {"type":"error"} reports) keep entering the mailbox, and after it returns, before
 * qz_free, they can still be drained with qz_recv_message. Thread-safe; mutually
 * exclusive with qz_destroy (call one or the other, never both). After it returns rt
 * must not be used again (no post); do not call qz_destroy afterwards either: destroy
 * forcibly shuts down and cancels pending async work (e.g. live timers), so only
 * qz_free may follow. */
void qz_wait_idle(qz_t *rt);

/* Liveness ping family (only present in ISOLATED builds, see the conditional
 * compilation below).
 *
 * Why conditional: these two functions are implemented in src/host/rt_host.c, which is
 * only compiled with QZ_PROCESS_MODEL=ISOLATED outside test builds. If the
 * declarations were unconditional, a THREAD-build host would **compile fine and blow
 * up at link time** (undefined reference to `qz_ping`) -- looking like a broken
 * build/configuration rather than "this compilation model has no cross-process
 * liveness to measure". So the declarations share the implementation's condition:
 * absent entirely in THREAD, visible at a glance with `#if` in the host.
 * Hosts that must run under both models use qz_ping_if_available() below.
 *
 * Return value semantics (identical for both functions): 0 = target loop responsive;
 * 1 = timeout = target loop blocked; -1 = argument/state error. */
#if defined(QZ_PROCESS_MODEL_ISOLATED) && !defined(QZ_USE_MOCK_LIBUV)

/* Liveness ping (host→main RT): send CONTROL ping (corr = monotonic seq) and wait for
 * the PONG the main RT's C read callback sends back directly (bypassing JS/msgq --
 * pong latency reflects only the health of the main RT process's uv loop, so a busy
 * JS does not cause false positives). The blocking wait happens on the calling thread
 * (short-sleep polling with backoff), and the receipt is filled in by the read
 * callback of the library's host-side thread; the mailbox is unaffected.
 * 0 = loop responsive (PONG within deadline); 1 = timeout = peer loop blocked (or
 * peer extremely busy but its read callback starved, see the design docs); -1 =
 * argument/state error (not ready, shutting down, channel dead -- process death has
 * its own EOF path). timeout_ms of 100–1000 is recommended. */
int qz_ping(qz_t *rt, int32_t timeout_ms);

/* Liveness ping to any worker in the tree (§8.2 path addressing): path = root-relative
 * slot chain (same as the command-plane target_path, e.g. {1001,1002} = sub worker 1002
 * of worker 1001 of the main RT). 0 = target loop responsive; 1 = timeout = target loop
 * blocked; -1 = argument/state error / path does not exist / intermediate channel dead
 * (a forward failure is receipted by the intermediate node, so -1 comes fast without
 * waiting out the timeout). PING is sent down hop by hop along the chain (the read
 * callback forwards at the C layer without consuming or entering JS), the target read
 * callback answers PONG directly (the echo path serves as pass-through marker) and it
 * travels up the tree; JS at the target level of intermediate nodes is not involved at
 * all. timeout_ms of 100–1000 is recommended. */
int qz_ping_path(qz_t *rt, const int32_t *path, int path_len,
                   int32_t timeout_ms);

#endif /* ISOLATED && !mock */

/* Returned when "this compilation model cannot do cross-boundary liveness probing".
 * Kept separate from -1 (argument/state error) on purpose: lumping "cannot measure"
 * into "bad argument" would leave the host unable to tell "my code is wrong" from
 * "this build has no boundary to measure at all" -- and those two call for completely
 * different follow-ups. */
#define QZ_PING_UNAVAILABLE (-2)

/* Liveness probe usable across compilation models (compiled in both models; the host
 * needs no #if and no knowledge of internal macros like QZ_PROCESS_MODEL_ISOLATED /
 * QZ_USE_MOCK_LIBUV):
 *   ISOLATED build → forwards directly to qz_ping;
 *   THREAD / mock test build → always returns QZ_PING_UNAVAILABLE. JS runs on a
 *   library-owned thread and there is no boundary between it and the host to ping,
 *   so "asking yourself whether you are responsive" is not a meaningful probe.
 *   Deliberately **not** returning 0 here: falsely reporting health is far more
 *   dangerous than plainly saying "cannot measure" -- the host would conclude the
 *   loop was verified when nothing was verified at all.
 * Returns 0 = responsive / 1 = blocked / -1 = argument or state error / -2 = not
 * measurable in this model. */
int qz_ping_if_available(qz_t *rt, int32_t timeout_ms);
/* Explicit collection of reference cycles (**the host-driven entry point for
 * deterministic GC**, see qz_config_t.gc_threshold).
 * Refcount-based reclamation (at refcount 0) is already immediate and deterministic
 * and needs no driving; this function only runs mark-sweep over reference cycles.
 * With the default config the engine's threshold-based automatic GC is off, so
 * cycles are collected in exactly two places: this function, or the control-plane
 * {"op":"gc"}. **Thread-safe**: enqueued and executed at a safe point of the main
 * executor's event loop (ISOLATED = main RT process / THREAD = qzjs thread);
 * returning 0 means enqueued (not yet collected). The amount collected is not
 * returned here -- for observability use the control-plane "gc" op (its receipt
 * carries heap_bytes back).
 * Returns 0 when successfully enqueued, -1 on argument/state error (invalid rt or
 * shutting down). */
int qz_gc(qz_t *rt);


/* Cross-model version of qz_ping_path, same return value semantics (path/path_len
 * semantics in the qz_ping_path comment; path is not read in THREAD builds). */
int qz_ping_path_if_available(qz_t *rt, const int32_t *path, int path_len,
                              int32_t timeout_ms);

/* Enqueue a control command (thread-safe, callable from any thread). bytes is the
 * command JSON, copied internally. Always returns -1 when control_plane=OFF.
 * Returns 0 on success, -1 on failure (OFF/OOM/invalid argument).
 * Commands are executed autonomously at safe points of the main executor's own event
 * loop (ISOLATED = main RT process / THREAD = qzjs thread); receipts arrive
 * asynchronously in the mailbox (fetched with qz_recv_message), carry the top-level
 * "ctl":true marker, and pass correl through unchanged for pairing.
 * Both entry points hard-reject (never silently produce an unpaired receipt, §5.3):
 *   - bytes with a top-level **numeric** "qzjs" key = the reserved namespace of
 *     channel-level system CONTROL (ready/idle/shutdown/ping/pong/pfail etc.),
 *     which the main RT consumes in place without routing
 *     -- the command would vanish silently, so it is refused;
 *   - missing "correl" (or non-string/empty): it is the only basis for pairing the
 *     receipt, so without it only an orphan receipt with correl="" would be posted
 *     to the mailbox, hence refused.
 *     **The only exception is op="interrupt"**: it is fire-and-forget (the effect is
 *     an atomic flag set on delivery; the command is enqueued only for a receipt
 *     nobody waits for), so a missing correl is **accepted**, returns 0, and no
 *     receipt entry is registered and nothing is enqueued -- otherwise it would
 *     still create an orphan receipt with correl="".
 *     An interrupt with correl goes the regular path (register + enqueue +
 *     receipt), as you like.
 * Design: control-plane design draft §1-§3 in git history. */
int qz_control(qz_t *rt, const char *bytes, size_t len);

/* ================================================================
 * TLS trust store (CA)
 * ================================================================
 * Append one PEM-format CA certificate to this rt's trust store. System CAs are
 * loaded as usual (the four paths Debian/RHEL/OpenSUSE/FreeBSD), and this store is
 * parsed **after** them -- it only adds trust roots, never replaces or weakens system
 * trust. Intended for private CAs, private PKI, and running real TLS regression with
 * self-signed certificates in CI.
 *
 * Certificate verification itself is unchanged: always VERIFY_REQUIRED + hostname
 * verification; any verification failure fails the handshake. This function
 * **provides no** switch to skip verification (that would widen the attack surface,
 * see item 4 of decision-principles' minimal philosophy in the brain pages).
 *
 * May be called repeatedly (multiple certificates). pem is copied internally, so the
 * caller's buffer can be released afterwards.
 * Returns 0 on success, -1 on failure (invalid argument / OOM).
 *
 * Thread constraint: this function takes no lock (it does not reuse the mailbox's
 * lock-free queue), so the caller must call it before JS starts executing -- after
 * qz_create and before posting the startup script. Calling it at runtime
 * concurrently with an in-flight handshake would modify the envelope being read by
 * someone else, which is not protected.
 *
 * **There is a trap under the ISOLATED execution model**: the host and the main RT are
 * two processes, each holding its own qz_t. Calling this after qz_create() on this
 * process's rt writes the **parent process's** trust store, while the process that
 * actually runs JS and performs the handshake is the qzjs-rt child (whose own ca_pem
 * stays empty) -- so the call is silently ineffective and fetch reports X509
 * verification failed: it looks like a certificate problem, when in fact the trust
 * store never reached the side doing the handshake. To get trust roots into the
 * ISOLATED child process, use the environment variable **QZ_CA_FILE=<pem file path>**
 * (qzjs --ca is its front end; qzjs-rt reads it at startup). Under the THREAD model
 * this function takes effect directly, no environment variable needed.
 *
 * In builds with QZ_WITH_TLS=OFF this function can still be called and returns
 * normally (there is no consumer). */
int qz_add_ca_pem(qz_t *rt, const char *pem);

/* ================================================================
 * Mailbox (outbound message mailbox)
 * ================================================================
 * Every message from library to host (JS postMessage, crash {"type":"error"} reports,
 * CONTROL receipts) enters a per-rt FIFO mailbox; qzjs calls no host function, so the
 * host picks its own thread and timing to consume. json is NUL-terminated UTF-8 (len
 * excludes the terminator).
 *
 * Consumption protocol (the only correct way when waiting on the fd; prevents lost
 * wakeups):
 *   1. Loop qz_recv_message(rt,&json,&len,0) until empty, processing each;
 *   2. read(qz_message_fd(rt),...) clearing the counter until EAGAIN;
 *   3. probe qz_recv_message(...,0) once more -- if there is a message go back to
 *      step 1, otherwise it is safe to block in poll.
 * (Drain mailbox, then fd, then re-check: a message is enqueued before the fd is
 * written, so this order guarantees no lost wakeup.)
 *
 * Single-consumer rule (strict): for a given rt, only one thread may call
 * qz_recv_message at a time. The outbound queue is lock-free MPSC, and pop is
 * lock-free with no CAS -- two threads popping concurrently would each read the same
 * head, so the same message would be delivered twice and the same node freed twice
 * (double free). The host must serialize cross-thread fetching and ownership
 * hand-off itself; even "fd-waiting coroutines" must stay on one thread.
 *
 * **Violations are no longer silent**: the library checks this contract at runtime. If
 * another thread calls qz_recv_message while one is already consuming, it gets **-1**
 * plus an explanation on stderr -- previously this was a double free and nothing went
 * red. The check is a per-rt atomic flag, taken **on entry and released on exit of
 * each call** (not permanent ownership), so a legitimate hand-off like "A drains, then
 * hands to B in order" is unaffected; the flag stays held while blocking, which is
 * exactly what a single consumer should look like. -1 is shared with
 * "argument/state error"; the stderr diagnostic is what tells them apart.
 * Unconsumed messages are released at qz_destroy/qz_free (no leak, no longer
 * reachable). The out fd is owned by rt: the host must not close it; it becomes
 * invalid after qz_free.
 * Linux-only (eventfd). */

/* Take one message from the mailbox. timeout_ms: 0 = pure poll, no wait; >0 = wait at
 * most that long; -1 = wait forever. Returns 0 = got one (*json is a malloc buffer,
 * release with qz_free_message); 1 = timeout (*json unchanged); -1 = argument/state
 * error, **or another thread is already consuming this rt's mailbox** (see the
 * single-consumer rule above; that case comes with an stderr diagnostic). */
int qz_recv_message(qz_t *rt, char **json, size_t *len, int timeout_ms);

/* Outbound message provenance. The C layer records these at the send point;
 * JS cannot forge them. `source` is the trust class, `context` the runtime
 * instance. */
typedef enum {
    QZ_MESSAGE_SOURCE_RUNTIME = 0,  /* qzjs internal reply/event */
    QZ_MESSAGE_SOURCE_CRASH   = 1,  /* uncaught error / crash report */
    QZ_MESSAGE_SOURCE_SCRIPT  = 2,  /* user script postMessage (untrusted) */
} qz_message_source_t;

typedef enum {
    QZ_MESSAGE_CONTEXT_MAIN   = 0,  /* main runtime */
    QZ_MESSAGE_CONTEXT_WORKER = 1,  /* worker runtime (worker_id set) */
} qz_message_context_t;

typedef struct qz_message_meta_s {
    int source;       /* qz_message_source_t */
    int context;      /* qz_message_context_t */
    int worker_id;    /* 0 for main / non-worker */
} qz_message_meta_t;

/* Same contract as qz_recv_message, also returning the C-layer metadata for
 * the message. `meta` may be NULL. The JSON payload is unchanged. */
int qz_recv_message_ex(qz_t *rt, char **json, size_t *len,
                       qz_message_meta_t *meta, int timeout_ms);

/* Release a message buffer returned by qz_recv_message. NULL-safe. */
void qz_free_message(void *json);

/* Return the rt mailbox's wakeup fd (eventfd, monotonic counter; non-blocking read,
 * CLOEXEC). Wait on it together with the host's own poll/epoll/select/kevent (adapt as
 * needed); read returns EAGAIN when nothing is readable. The waiting itself is
 * already done inside qz_recv_message -- hosts only need this fd when they organize
 * their own event loop. Returns -1 on (rare) failure. */
int qz_message_fd(qz_t *rt);

/* Release an object (NULL-safe). Dual role: given the rt from qz_create → drain the
 * mailbox, close the wakeup fd, release config buffers and rt (precondition: already
 * settled via qz_wait_idle); given a bare malloc block produced by qz_compile etc. →
 * plain free. Distinguished internally by magic.
 *
 * **The precondition is hard**: when the thread has not been joined
 * (thread_joined == 0) it **touches nothing** -- no rt release, no mailbox drain, no
 * wakeup fd close. Releasing rt would be UAF; draining and closing the fd are just as
 * unsafe: draining races the producer's enqueue (dropping messages and freeing nodes
 * the producer holds), and closing the fd lets the producer write to an fd number the
 * host may have reused. Only an explanation on stderr. The return type is void, so the
 * host cannot detect this refusal programmatically -- it must rely on qz_destroy
 * (which joins) or call qz_wait_idle first. */
void qz_free(void *ptr);

/* ================================================================
 * Extension interface
 * ================================================================ */

typedef struct qz_ext_t qz_ext_t;

struct qz_ext_t {
    const char *name;
    int (*init)(qz_ext_t *ext, qz_t *rt);
    void (*destroy)(qz_ext_t *ext, qz_t *rt);
    int (*suspend)(qz_ext_t *ext, qz_t *rt);
    int (*resume)(qz_ext_t *ext, qz_t *rt);
    void *user_data;
};

/* Forward declaration for JSContext (kept for extension ABI compatibility) */
struct JSContext;

#ifdef __cplusplus
}
#endif

#endif /* QZ_H */
