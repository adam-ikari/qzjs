/*
 * qzjs IPC Process — parent-side spawn / handshake / terminate (M-P1)
 *
 * Tree-edge duplex channel between a parent runtime and a child process.
 * Parent spawns child via fork+exec of qzjs-rt; child inherits one end of
 * a socketpair via --parent-fd. Both sides exchange a CONTROL handshake
 * envelope (FlatBuffers wire format) before any application messages flow.
 *
 * Frame format (on the wire): 4-byte LE length prefix + envelope bytes.
 *
 * Design: docs/plans/2026-09-04-multi-process-model.md §3, §5, §9.2, M-P1.
 */

#ifndef QZ_IPC_PROCESS_H
#define QZ_IPC_PROCESS_H

#include "qzjs/qzjs.h"
#include "ipc_envelope.h"
#include <stdint.h>
#include <sys/types.h>   /* pid_t */

#ifdef QZ_USE_MOCK_LIBUV
#include "mock_libuv.h"
#else
#include <uv.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ── Opaque handle — declared up front so the framing/terminate prototypes
 * below can use qz_proc_t without pulling in uv types (review: the typedef
 * used to sit mid-declaration list). Guarded: base/qz_rt.h forward-declares
 * the same name (it must not include this header under mock libuv), and a
 * repeated typedef is an error under -Wpedantic. */
#ifndef QZ_PROC_T_DEFINED
#define QZ_PROC_T_DEFINED
typedef struct qz_proc_s qz_proc_t;
#endif

/* ── Constants ── */

#define QZ_IPC_PROTO_VERSION    1
#define QZ_IPC_ROLE_WORKER      0
#define QZ_IPC_ROLE_MAIN        1   /* M-P2: main RT process (host↔main RT channel) */

/* Local labels of the main RT channel (§4.3 hop-relative addressing): host=0, main RT=1. */
#define QZ_IPC_HOST_ID          0
#define QZ_IPC_MAIN_ID          1
#define QZ_IPC_HANDSHAKE_TIMEOUT_MS  5000
#define QZ_IPC_TERMINATE_TIMEOUT_MS  2000
#define QZ_IPC_READ_BUF_SIZE    65536

/* Fixed child channel fd (spawn layering): when building argv, callers always
 * write 3 for --parent-fd; inside qz_proc_spawn, after the socketpair, the forked
 * child dup2's its end onto this fixed fd before execv. The fixed value lets callers
 * build argv even when the fd is unknown at runtime (POSIX reserves 0/1/2 for stdio,
 * 3 is the first free fd; the child has its own fd table, so dup2 unconditionally
 * overwrites 3). The JS side (polyfill/src/worker.js) hardcodes "--parent-fd" "3"
 * when building argv; keep it in sync with this constant. */
#define QZ_IPC_CHANNEL_FD    3


/* ── Framing (length-prefixed, blocking I/O for handshake) ── */

/* Write a 4-byte LE length prefix + data to fd (blocking, full write).
 * Returns 0 on success, -1 on error. */
int qz_ipc_write_frame(int fd, const uint8_t *data, size_t len);

/* Read one length-prefixed frame from fd (blocking).
 * deadline_ms: ABSOLUTE monotonic deadline (now_ms() + timeout) — the frame
 * must complete before it. Same convention as the spawn/terminate callers. */
int qz_ipc_read_frame(int fd, uint8_t **out_frame, size_t *out_len,
                        int64_t deadline_ms);

/* ── Handshake JSON helpers ── */

/* Build handshake payload: {"v":V,"role":R,"id":I}
 * Returns string length (excl NUL). cap must be >= 40. */
size_t qz_ipc_build_handshake(char *out, size_t cap, int role, int id);

/* Build ack payload: {"ok":O,"v":V}
 * Returns string length (excl NUL). cap must be >= 24. */
size_t qz_ipc_build_ack(char *out, size_t cap, int ok);

/* ── M-P2 main RT channel CONTROL protocol (§6.1) ──
 * payload = JSON tagged with "qzjs" (parsed with cJSON, same ruling as the handshake:
 * do not hand-roll it):
 *   {"qzjs":1,"ready":V}      V=1 init ready / 0 failed (host decides qz_create from it)
 *   {"qzjs":1,"idle":V}       V=0 host requests idle / 1 main RT drained and judged idle (ack)
 *   {"qzjs":1,"shutdown":1}   graceful shutdown (coexists with M-P1's {"cmd":"shutdown"})
 * CONTROL payloads without the "qzjs" tag belong to the layer above (control-plane
 * messages/application); classify returns NONE for them. */
#define QZ_IPC_CTL_READY_OK   "{\"qzjs\":1,\"ready\":1}"
#define QZ_IPC_CTL_READY_ERR  "{\"qzjs\":1,\"ready\":0}"
#define QZ_IPC_CTL_IDLE_REQ   "{\"qzjs\":1,\"idle\":0}"
#define QZ_IPC_CTL_IDLE_ACK   "{\"qzjs\":1,\"idle\":1}"
#define QZ_IPC_CTL_SHUTDOWN_MSG "{\"qzjs\":1,\"shutdown\":1}"
#define QZ_IPC_CTL_CLOSING      "{\"qzjs\":1,\"closing\":1}"   /* M-P4 §9.3:
                                         * worker notifies the parent before
                                         * closing itself (EOF no longer
                                         * counts as a crash triggering onerror) */
#define QZ_IPC_CTL_PING_MSG   "{\"qzjs\":1,\"ping\":1}"   /* liveness probe:
                                         * host→peer; the peer's C read callback
                                         * answers in place.
                                         * Cross-level form adds "tp":[u16 chain]
                                         * (§8.2 root-relative slot chain,
                                         * host→any worker): intermediate nodes
                                         * forward along the chain (read-callback
                                         * forwarding, not consuming); the target
                                         * read callback answers directly. */
#define QZ_IPC_CTL_PONG_MSG   "{\"qzjs\":1,\"pong\":1}"   /* liveness reply:
                                         * the peer read callback echoes corr
                                         * (= ping seq).
                                         * Cross-level PONG echoes "tp" (pass-through
                                         * marker: an intermediate node sees tp and
                                         * forwards it up the parent channel,
                                         * without absorbing it into its own
                                         * ping_seq pairing slot). */
#define QZ_IPC_CTL_PFAIL_FMT  "{\"qzjs\":1,\"pfail\":1,\"corr\":%d}"  /* cross-level
                                         * ping forward failure (no matching child
                                         * slot/channel dead): intermediate node
                                         * replies corr=seq so the host fails
                                         * fast (-1, no pointless timeout wait). */
#define QZ_IPC_CTL_GC_MSG     "{\"qzjs\":1,\"gc\":1}"   /* host explicitly drives GC
                                         * (qz_gc()): the main RT read callback
                                         * converts it into msgq flags=QZ_MSG_FLAG_GC_RUN,
                                         * and JS_RunGC runs in place at the wake
                                         * split point. It does **not** go through
                                         * the control plane -- it is not gated by
                                         * the control_plane setting (works even in
                                         * OFF mode) and has no correl/
                                         * receipt. Under the multi-process model GC
                                         * exists only in the main RT process, and
                                         * the host process has no JS, so it must
                                         * cross processes; if workers each had a
                                         * JSRuntime (tree topology), the command
                                         * could be sent hop by hop by target_path
                                         * and reuse the existing CONTROL
                                         * routing. */
typedef enum {
    QZ_IPC_CTL_NONE = 0,   /* non-M-P2 protocol CONTROL payload */
    QZ_IPC_CTL_READY,
    QZ_IPC_CTL_IDLE,
    QZ_IPC_CTL_SHUTDOWN,
    QZ_IPC_CTL_SYSTEM,     /* other system messages tagged "qzjs" (M-P4 closing etc.):
                              * channel-level; not routed into the control-plane command
                              * router (CTL-1) */
    QZ_IPC_CTL_PING,       /* liveness probe (payload {"qzjs":1,"ping":1},
                              * cross-level adds "tp") */
    QZ_IPC_CTL_PONG,       /* liveness reply (payload {"qzjs":1,"pong":1},
                              * cross-level echoes "tp") */
    QZ_IPC_CTL_PFAIL,      /* cross-level ping forward failure ({"qzjs":1,"pfail":1,
                              * "corr":seq}) */
    QZ_IPC_CTL_GC,         /* explicit GC drive ({"qzjs":1,"gc":1}, qz_gc()):
                              * main RT read callback turns it into msgq flags=GC_RUN
                              * and runs it in place */
} qz_ipc_ctl_kind_t;

/* Extract the "tp" array from a cross-level ping/pong payload (u16 slot chain, §8.2
 * root-relative). Returns the element count (0 = no tp = single-hop form). */
int qz_ipc_ping_tp(const uint8_t *payload, uint32_t len,
                     int32_t *out, int cap);

/* Decide whether a CONTROL payload is an M-P2 protocol message; on a hit
 * *out_val = the value of the corresponding key (ready: 1=ok/0=fail;
 * idle: 0=request/1=ack; shutdown: 1). Returns NONE for non-protocol payloads
 * (*out_val untouched). */
qz_ipc_ctl_kind_t qz_ipc_ctl_classify(const uint8_t *payload,
                                          uint32_t len, int *out_val);

/* Main RT process side: emit one M-P2 CONTROL protocol message (source=1, target=0,
 * kind=CONTROL). */
int qz_ipc_child_emit_ctl(const char *json);

/* Host side: send one M-P2 CONTROL protocol message over the main RT channel
 * (source=0, target=1). */
int qz_proc_post_ctl(qz_proc_t *proc, const char *json);
/* Channel handle — see typedef above (qz_proc_t), defined at the top of
 * this header so declarations can reference it. */

/* Read callback (qz_proc_start_read_cb): cb(user, kind, source, corr, payload, len).
 * payload == NULL means peer-death/EOF (not called again afterwards; kind/source/corr
 * are meaningless then); kind = IPC_ENV_KIND_*, source = envelope source label,
 * corr = STORAGE relay correlation id (always 0 for non-STORAGE frames). The receiver
 * dispatches on these (e.g. the M-P2 host side separates CONTROL protocol messages from
 * MESSAGE data; a STORAGE owner echoes the reply back with corr unchanged).
 *
 * Kept outside the QZ_USE_MOCK_LIBUV branch: it is a plain function-pointer typedef with
 * no libuv dependency, and qz_proc_start_read_cb is declared outside the branch and
 * needs it -- keeping it inside would make this header non-self-contained in mock test
 * builds (anyone including it from a mock TU would fail to compile). */
typedef void (*qz_proc_msg_cb_t)(void *user, int8_t kind, int32_t source,
                                   int32_t corr,
                                   const uint8_t *payload, uint32_t len);

#ifndef QZ_USE_MOCK_LIBUV
/* Full struct body is private to ipc_process.c (real-libuv pipe APIs).
 * Mock test builds (QZ_USE_MOCK_LIBUV) only see the opaque typedef. */
/* Outbound spill buffer (lossless backpressure): frames append here when
 * send() hits EAGAIN; a 1ms uv_timer flushes while non-empty. */
typedef struct qz_tx_s {
    uint8_t    *buf;
    size_t      len;
    size_t      cap;
    uv_timer_t  timer;
    int         fd;             /* socket fd to send on, -1 until first use */
    int         timer_active;
} qz_tx_t;

/* Hard cap on pre-ready frame staging: exceeding it means a protocol anomaly, and
 * create fails explicitly (§5.3). */
#define QZ_PROC_PRE_FRAMES_MAX 256

struct qz_proc_s {
    uv_pipe_t pipe;           /* duplex pipe to child (parent end) */
    pid_t     pid;            /* child PID */
    int       id;             /* local slot id (source label / handshake expectation) */
    int       role;           /* QZ_IPC_ROLE_* */
    int       state;          /* qz_proc_state_t */
    void     *parent_rt;      /* parent qz_t* (for callbacks) */
    /* CTL-1: when >0, command-class CONTROL envelopes arriving on this channel go
     * through qz_control_route tree routing (the value is this node's slot id);
     * 0 = no routing (the host-side read callback hands them to msg_cb). */
    int32_t   ctl_route_id;
    /* Read accumulator: frames = [4-byte LE len][envelope]; async reads via
     * qz_proc_start_read / qz_proc_start_read_cb. */
    uint8_t  *rbuf;
    size_t    rbuf_cap;
    size_t    rbuf_len;
    uint32_t  frame_len;      /* 0 = need 4-byte header */
    int       pipe_inited;    /* uv_pipe_init done (close via uv_close) */
    qz_tx_t tx;             /* outbound spill buffer + flush timer */
    /* JS-managed delivery mode (spawn layering, Phase B): when non-NULL, decoded
     * envelopes go straight to msg_cb (bridge.c's pal.processOnMessage) instead of
     * being pushed to the parent msgq, with no worker-slot reap either. On
     * EOF/peer-death, called once with payload=NULL and marked DEAD. */
    void              *msg_user;
    qz_proc_msg_cb_t msg_cb;
    /* pre-ready frame buffer during create (M-P6): the top-level postMessage of
     * the main RT form's initial script can land on the channel before CONTROL{ready}.
     * qz_proc_wait_ready_raw stages non-ready frames that arrive before ready here;
     * after qz_proc_start_read_cb registers the read callback they are replayed to
     * msg_cb in FIFO order. payload is malloc'd per frame, released after replay or
     * when proc is reclaimed. */
    struct qz_proc_pre_frame {
        int8_t   kind;
        int32_t  source;
        int32_t  corr;
        uint32_t len;
        uint8_t *payload;
    } *pre_frames;
    int   n_pre_frames;
    int   cap_pre_frames;
    /* libuv-idiomatic multi-handle reclaim: proc embeds two handles (pipe +
     * tx flush timer), qz_proc_free uv_close's both, and proc memory is freed in
     * the last close callback (close_pending counts outstanding closes).
     * freed makes qz_proc_free idempotent (no double free / second uv_close). */
    int       close_pending;
    int       freed;
    /* ── Liveness ping/pong (parent → sub worker, mirrors rt->ping_seq/pong_seq) ──
     * ping_seq = monotonic sequence assigned by the initiator (written on the JS
     * thread); pong_seq = echoed sequence of the last PONG received (filled in by the
     * host-side thread or by qz_proc_ping scanning frames synchronously); compare to
     * judge whether the peer loop is responsive. Single flight: JS calls
     * synchronously, so at most one ping per proc at a time. */
    int32_t   ping_seq;       /* atomic */
    int32_t   pong_seq;       /* atomic */
};
#endif /* !QZ_USE_MOCK_LIBUV */

/* Parse handshake JSON → version/role/id. Returns 0 ok, -1 fail. */
int qz_ipc_parse_handshake(const char *json, int *out_v,
                             int *out_role, int *out_id);

/* Parse ack JSON → ok/version. Returns 0 ok, -1 fail. */
int qz_ipc_parse_ack(const char *json, int *out_ok, int *out_v);


typedef enum {
    QZ_PROC_BUILD = 0,   /* pipe opened, awaiting handshake */
    QZ_PROC_RUN   = 1,   /* handshake done, application messages flow */
    QZ_PROC_DEAD  = 2    /* peer EOF or killed */
} qz_proc_state_t;
/* ── Parent-side channel handle ── */
/* Spawn a child process over a socketpair channel (the spawn-layering primitive).
 * Creates the socketpair, fork+exec; the child's channel end is dup2'd to
 * QZ_IPC_CHANNEL_FD (3), so caller-built argv references --parent-fd 3.
 *
 * exe:  path to any executable; NULL/empty → auto-detect qzjs-rt (QZ_RT_SERVER
 *       env / /proc/self/exe dir + "qzjs-rt" / QZ_RT_PATH).
 * argv: caller-built argv (argv[0] = program name), including child args such as
 *       --parent-fd 3; what is executed is the exe path (argv[0] is only the
 *       display name).
 * role/id:  expected handshake (child sends {"v":V,"role":role,"id":id}); role<0 →
 *           skip the handshake.
 * require_handshake: 0 → go straight to QZ_PROC_RUN after spawn, no handshake
 *           (for arbitrary executables whose child does not speak the qzjs
 *           envelope protocol).
 * script_src/script_len: optional startup source. When non-NULL, written to the
 *   pipe **before** the handshake with qz_ipc_write_frame (4-byte length prefix +
 *   raw bytes); the child reads it from the same pipe in --script-stdin form. This
 *   is the proper script transport: the source only ever moves through memory and
 *   the socketpair, and **never touches disk**. When NULL the child can only use
 *   --script PATH (hence argv length limits and plaintext temp files).
 * bytecode_src/bytecode_len: optional startup bytecode (binary). Same mechanism,
 *   written **after** the source frame (stacked independently; the child reads one
 *   frame per flag in the fixed order --script-stdin/--bytecode-stdin). This keeps
 *   host initial_bytecode off disk entirely.
 *   Ordering (full-duplex socketpair, no deadlock): parent write(source[,bytecode])
 *   → child read → child write(handshake) → parent read(handshake) → parent
 *   write(ack).
 * Returns 0 on success, qz_err_t (<0) on failure. */
int qz_proc_spawn(qz_t *parent, qz_proc_t *proc,
                   const char *exe,
                   char *const argv[],
                   int role, int id,
                   int require_handshake,
                   const char *script_src, size_t script_len,
                   const void *bytecode_src, size_t bytecode_len);
/* 3-tier termination (§9.2):
 *  1. Send CONTROL{shutdown} envelope
 *  2. Poll for child exit up to timeout_ms (default 2000ms)
 *  3. If still alive: kill(SIGKILL) + waitpid (reap)
 * Returns 0 if child exited (graceful or killed), -1 on error. */
int qz_proc_terminate(qz_proc_t *proc, int timeout_ms);
/* Install async reads on the channel: inbound envelopes decode → parent's
 * msgq push (source = child slot id) + wake. Called by the process-backend
 * worker create after a successful handshake. EOF → state DEAD. */
void qz_proc_start_read(qz_proc_t *proc);

/* JS-managed delivery mode (spawn layering): like qz_proc_start_read, but decoded
 * envelopes are handed to cb(user, payload, len) instead of being pushed to the
 * parent msgq; payload=NULL means peer-death/EOF (not called again afterwards).
 * proc must already be RUN. cb runs on the thread owning the read callback
 * (parent loop thread = JS thread, so it may call JS directly). Passing NULL for
 * cb restores msgq mode. */
void qz_proc_start_read_cb(qz_proc_t *proc, qz_proc_msg_cb_t cb,
                             void *user);

/* Host-side second half of create handshake (ISOLATED): after the M-P1 handshake
 * ack, the main RT first evals the initial script and then emits CONTROL{ready} --
 * top-level postMessage frames can land on the channel before ready. Before
 * uv_read_start is registered, read frames with blocking raw-fd reads until ready
 * (byte-exact, no racing the read callback for bytes); non-ready frames before ready
 * are staged in pre_frames and replayed synchronously to msg_cb in FIFO order once
 * qz_proc_start_read_cb registers the read callback.
 * Returns 0 = ready arrived (*out_ok: 1 success / 0 main RT init failed);
 * -1 = EOF/timeout/decode failure/pre-ready frames over QZ_PROC_PRE_FRAMES_MAX/
 *      allocation failure (explicit-failure semantics, §5.3). */
int qz_proc_wait_ready_raw(qz_proc_t *proc, int64_t deadline_ms, int *out_ok);

/* Opaque handle lifecycle — worker.c (compiled in mock test builds too)
 * only sees the pointer; the uv_pipe_t body stays private to ipc_process.c
 * (mock_libuv.h has no uv_pipe_t). */
qz_proc_t *qz_proc_new(void);
void qz_proc_free(qz_proc_t *proc);   /* destroy + free struct */
/* ── Liveness ping (worker process→sub worker, mirrors qz_ping in rt_host.c) ──
 * Sends CONTROL{"qzjs":1,"ping":seq} (corr = seq) and blocks waiting for the PONG
 * that the sub worker's C read callback sends back directly (bypassing JS/msgq).
 * While waiting, uv read callbacks do not run (JS call is synchronous), so this
 * function drives frame parsing itself with poll+recv: PONG wakes it by matching
 * corr; other frames are buffered into rbuf for the read callback to consume
 * normally on its next activity (no JS reentry). Returns 0 = responsive; 1 =
 * timeout (peer loop blocked); -1 = bad argument/state or dead channel
 * (EOF/POLLHUP). */
int qz_proc_ping(qz_proc_t *proc, int32_t timeout_ms);

/* ── Child-side emit channel ──
 * The child process (qzjs-rt) registers its inherited --parent-fd here so
 * bridge.c's js_pal_worker_emit can send envelopes upstream without a
 * qz_proc_t (parent-side handle). Single channel per process. */
void qz_ipc_child_set_channel(int fd);
/* Child-side outbound queue init (spill buffer + flush timer on the child's
 * loop). fd is the inherited --parent-fd. */
void qz_ipc_child_tx_init(uv_loop_t *loop, int fd);
/* Child channel fd, -1 if unset. */
int qz_ipc_child_channel(void);
int qz_ipc_child_emit(int32_t source, int32_t target, int8_t kind,
                        int32_t corr,
                        const uint8_t *payload, uint32_t payload_len);
/* Blocking whole-frame send (for M-P4 synchronous storage RPC): drain the spill
 * buffer first, then poll+send; parent dead → -1. corr semantics as in
 * qz_ipc_child_emit. */
int qz_ipc_child_emit_sync(int32_t source, int32_t target, int8_t kind,
                             int32_t corr,
                             const uint8_t *payload, uint32_t payload_len);
/* For M-P4 synchronous storage RPC: synchronously drain the outbound spill buffer;
 * query whether unsent frames remain. */
void qz_ipc_child_tx_flush(void);
int qz_ipc_child_tx_pending(void);

/* ── M-P4 synchronous storage RPC (§10.2, the transport half of the single-owner
 * proxy) ──
 * The worker process's localStorage proxy needs a synchronous primitive:
 * "send request → block for reply". The implementation (frame accumulation +
 * poll/recv wait + STORAGE reply capture) lives in rt_main.c (which owns the child
 * pipe read state g_rx / g_server_mode); the libqzjs side reaches it through a
 * registered function pointer -- isomorphic to qz_ipc_child_set_channel: the CLI/host
 * process never registers it, so evaluating pal.storageSync errors (unreachable
 * outside a worker process).
 *
 * Semantics: send one kind=STORAGE envelope upstream (target=parent), then block
 * waiting for the matching reply (single flight: no concurrency during a synchronous
 * JS call -- this node itself; relayed requests from the subtree are distinguished by
 * corr, see ipc_envelope.h field id 4). Other frames arriving meanwhile go into msgq
 * as usual (the wake is not consumed; the main loop dispatches them on the next
 * uv_run, nothing is dropped); if the parent process dies (fd EOF) → set
 * shutting_down, take the orphan-suicide path and return -1. */
typedef int (*qz_ipc_storage_sync_fn)(
    qz_t *rt, const uint8_t *payload, uint32_t payload_len,
    uint8_t **out_reply, uint32_t *out_reply_len);
void qz_ipc_child_set_storage_sync(qz_ipc_storage_sync_fn fn);
int qz_ipc_child_storage_sync(qz_t *rt, const uint8_t *payload,
                                uint32_t payload_len,
                                uint8_t **out_reply, uint32_t *out_reply_len);

/* Post an envelope to child (async; 0 = queued/sent, -1 = failed). */
int qz_proc_post(qz_proc_t *proc,
                   int32_t source, int32_t target, int8_t kind,
                   int32_t corr,
                   const uint8_t *payload, uint32_t payload_len);


/* Close pipe and reap child if still alive. NULL-safe on pipe. */
void qz_proc_destroy(qz_proc_t *proc);

#ifdef __cplusplus
}
#endif

#endif /* QZ_IPC_PROCESS_H */
