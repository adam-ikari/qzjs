/*
 * qzjs IPC Process — parent-side spawn / handshake / terminate (M-P1)
 *
 * Design: docs/plans/2026-09-04-multi-process-model.md §3, §5, §9.2, M-P1.
 * Linux-only (AF_UNIX socketpair, fork+exec, SIGKILL+waitpid).
 *
 * Frame format: [4-byte LE length][envelope bytes]
 * Handshake (§3.3): child sends Envelope{kind=CONTROL,
 *   payload=JSON{"v","role","id"}}; parent validates, replies
 *   Envelope{kind=CONTROL, payload=JSON{"ok","v"}}. Parent blocks 5s.
 */

#include "ipc_process.h"
#include "base/qz_rt.h"
#include <cJSON.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <poll.h>
#include <time.h>
#include <sched.h>   /* sched_yield: spin wait in qz_proc_ping */
#include <stdio.h>

/* ── Helpers ── */

#define QZ_IPC_STARTUP_TIMEOUT_MS 30000

/* All fds written here are socketpair(AF_UNIX) sockets. Use send() with
 * MSG_NOSIGNAL so a write to a dead peer returns EPIPE instead of raising
 * SIGPIPE and killing the whole host process (C2). This is precise — it does
 * not touch the process-wide SIGPIPE disposition the way signal(SIGPIPE,
 * SIG_IGN) would, so embedding hosts keep their own signal handling. */
static int write_all(int fd, const void *buf, size_t len)
{
    const char *p = (const char *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, p + off, len - off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static int write_all_deadline(int fd, const void *buf, size_t len,
                              int64_t deadline_ms)
{
    const char *p = (const char *)buf;
    size_t off = 0;
    while (off < len) {
        int64_t remaining = deadline_ms - qz_now_ms();
        if (remaining <= 0) return -1;
        struct pollfd pfd = { .fd = fd, .events = POLLOUT };
        int pr = poll(&pfd, 1, (int)remaining);
        if (pr <= 0) return -1;
        if (pfd.revents & (POLLERR | POLLNVAL | POLLHUP)) return -1;
        if (!(pfd.revents & POLLOUT)) return -1;
        ssize_t n = send(fd, p + off, len - off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                continue;
            return -1;
        }
        if (n == 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

static int qz_ipc_write_frame_deadline(int fd, const uint8_t *data, size_t len,
                                       int64_t deadline_ms)
{
    if (len > 0xFFFFFFFFu) return -1;
    uint8_t hdr[4];
    qz_wr32(hdr, (uint32_t)len);
    if (write_all_deadline(fd, hdr, sizeof hdr, deadline_ms) < 0) return -1;
    if (len > 0 && write_all_deadline(fd, data, len, deadline_ms) < 0) return -1;
    return 0;
}

static int read_all_deadline(int fd, void *buf, size_t len, int64_t deadline_ms)
{
    char *p = (char *)buf;
    size_t off = 0;
    while (off < len) {
        int64_t remaining = deadline_ms - qz_now_ms();
        if (remaining <= 0) return -1;
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, (int)remaining);
        if (pr <= 0) return -1;
        if (pfd.revents & (POLLERR | POLLNVAL)) return -1;
        if (!(pfd.revents & POLLIN)) return -1;
        ssize_t n = read(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

/* ── Framing ── */

int qz_ipc_write_frame(int fd, const uint8_t *data, size_t len)
{
    if (len > 0xFFFFFFFFu) return -1;
    uint8_t hdr[4];
    qz_wr32(hdr, (uint32_t)len);
    if (write_all(fd, hdr, 4) < 0) return -1;
    if (len > 0 && write_all(fd, data, len) < 0) return -1;
    return 0;
}

int qz_ipc_read_frame(int fd, uint8_t **out_frame, size_t *out_len,
                        int64_t deadline_ms)
{
    uint8_t hdrbuf[4];
    if (read_all_deadline(fd, hdrbuf, 4, deadline_ms) < 0) return -1;
    uint32_t flen = qz_rd32(hdrbuf);
    if (flen > 256u * 1024 * 1024) return -1;
    uint8_t *frame = (uint8_t *)malloc(flen ? flen : 1);
    if (!frame) return -1;
    if (flen > 0 && read_all_deadline(fd, frame, flen, deadline_ms) < 0) {
        free(frame);
        return -1;
    }
    *out_frame = frame;
    *out_len = flen;
    return 0;
}

/* ── Handshake JSON ── */

size_t qz_ipc_build_handshake(char *out, size_t cap, int role, int id)
{
    int n = snprintf(out, cap, "{\"v\":%d,\"role\":%d,\"id\":%d}",
                     QZ_IPC_PROTO_VERSION, role, id);
    return (n < 0 || (size_t)n >= cap) ? 0 : (size_t)n;
}

size_t qz_ipc_build_ack(char *out, size_t cap, int ok)
{
    int n = snprintf(out, cap, "{\"ok\":%d,\"v\":%d}",
                     ok ? 1 : 0, QZ_IPC_PROTO_VERSION);
    return (n < 0 || (size_t)n >= cap) ? 0 : (size_t)n;
}

/* ── Handshake / ack parsing ──
 *
 * Why this must live in C: both call sites are in windows where JS is not
 * reentrant -- the synchronous handshake window of the parent's qz_proc_spawn, and
 * the child's rt_main startup order, where handshake/ack (lifecycle step 2) comes
 * before qz_t init (step 3), so no JS context exists yet and JS_ParseJSON is
 * unavailable (ruling: docs/architecture/c-js-layering.md §6.6). Field extraction
 * uses vendored cJSON (user instruction: do not hand-roll). The messages are produced
 * by build_handshake/build_ack in this file, so the format is self-produced and
 * self-consumed. */

int qz_ipc_parse_handshake(const char *json, int *out_v,
                             int *out_role, int *out_id)
{
    cJSON *j = cJSON_Parse(json);
    if (!j) return -1;
    int rc = -1;
    const cJSON *vv = cJSON_GetObjectItemCaseSensitive(j, "v");
    const cJSON *role = cJSON_GetObjectItemCaseSensitive(j, "role");
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(j, "id");
    if (cJSON_IsNumber(vv) && cJSON_IsNumber(role) && cJSON_IsNumber(id)) {
        *out_v = vv->valueint;
        *out_role = role->valueint;
        *out_id = id->valueint;
        rc = 0;
    }
    cJSON_Delete(j);
    return rc;
}

int qz_ipc_parse_ack(const char *json, int *out_ok, int *out_v)
{
    cJSON *j = cJSON_Parse(json);
    if (!j) return -1;
    int rc = -1;
    const cJSON *ok = cJSON_GetObjectItemCaseSensitive(j, "ok");
    const cJSON *vv = cJSON_GetObjectItemCaseSensitive(j, "v");
    if (cJSON_IsNumber(ok) && cJSON_IsNumber(vv)) {
        *out_ok = ok->valueint;
        *out_v = vv->valueint;
        rc = 0;
    }
    cJSON_Delete(j);
    return rc;
}

/* Extract the "tp" array of a cross-level ping ({"qzjs":1,"ping":N,"tp":[...]} / same
 * field echoed in PONG). Returns the element count (0 = no tp = single-hop form).
 * Stack buffer + cJSON (same ruling as classify: no hand-rolled parsing); shared by
 * the read callback and main RT g_rx sides. */
int qz_ipc_ping_tp(const uint8_t *payload, uint32_t len,
                     int32_t *out, int cap)
{
    if (!payload || len == 0 || len > 256) return 0;
    char buf[257];
    memcpy(buf, payload, len);
    buf[len] = '\0';
    cJSON *j = cJSON_Parse(buf);
    if (!j) return 0;
    int n = 0;
    const cJSON *tp = cJSON_GetObjectItemCaseSensitive(j, "tp");
    if (cJSON_IsArray(tp)) {
        const cJSON *e = NULL;
        cJSON_ArrayForEach(e, tp) {
            if (n >= cap) break;
            if (cJSON_IsNumber(e)) out[n++] = (int32_t)e->valuedouble;
        }
    }
    cJSON_Delete(j);
    return n;
}

/* ── Binary path detection ── */

/* Resolve the qzjs-rt binary path. On success returns a malloc'd string;
 * on failure returns NULL and sets *oom to 1 iff an allocation failed (so
 * the caller can distinguish NO_MEMORY from NOT_FOUND — a plain strdup OOM
 * used to be misreported as "binary not found"). */
static char *resolve_binary(const char *binary_path, int *oom)
{
    if (binary_path && binary_path[0]) {
        char *r = strdup(binary_path);
        if (!r) *oom = 1;
        return r;
    }

    const char *env = getenv("QZ_RT_SERVER");
    if (env && env[0]) {
        char *r = strdup(env);
        if (!r) *oom = 1;
        return r;
    }

    /* Try /proc/self/exe directory + "/qzjs-rt" */
    char self[4096];
    ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (n > 0) {
        self[n] = '\0';
        char *slash = strrchr(self, '/');
        if (slash) {
            size_t dlen = (size_t)(slash - self) + 1;
            char *path = (char *)malloc(dlen + sizeof("qzjs-rt") + 1);
            if (!path) {
                *oom = 1;
            } else {
                memcpy(path, self, dlen);
                memcpy(path + dlen, "qzjs-rt", sizeof("qzjs-rt") - 1);
                path[dlen + sizeof("qzjs-rt") - 1] = '\0';
                if (access(path, X_OK) == 0)
                    return path;
                free(path);
            }
        }
    }

#ifdef QZ_RT_PATH
    if (access(QZ_RT_PATH, X_OK) == 0) {
        char *r = strdup(QZ_RT_PATH);
        if (!r) *oom = 1;
        return r;
    }
#endif

    return NULL;
}

/* Blocking reap with EINTR retry. Used on spawn-failure and terminate/destroy
 * paths where the child is known to be exiting (channel EOF or SIGKILL sent),
 * so waitpid returns promptly and blocking is safe. */
static void proc_reap_blocking(pid_t pid)
{
    int status;
    pid_t r;
    do { r = waitpid(pid, &status, 0); } while (r < 0 && errno == EINTR);
}

/* ── Parent side: spawn ── */

int qz_proc_spawn(qz_t *parent, qz_proc_t *proc,
                   const char *exe,
                   char *const argv[],
                   int role, int id,
                   int require_handshake,
                   const char *script_src, size_t script_len,
                   const void *bytecode_src, size_t bytecode_len)
{
    if (!proc || !argv) return QZ_ERR_INVALID_ARG;
    memset(proc, 0, sizeof(*proc));
    proc->pid = -1;
    proc->id = id;
    proc->role = role;
    proc->state = QZ_PROC_BUILD;
    proc->parent_rt = parent;
    int kill_err = QZ_ERR_GENERIC;   /* refined per failure cause below */

    int oom = 0;
    /* strict mode: ignore any binary_path from JS (that would be arbitrary execv).
     * Force the default chain of resolve_binary(NULL) -- QZ_RT_SERVER / the qzjs-rt
     * sitting next to /proc/self/exe / the compile-time QZ_RT_PATH; all three are
     * host-controlled paths, not something JS can choose. Nested workers (spawning
     * again) therefore keep working. */
    if (parent && parent->config.strict_mode) exe = NULL;
    char *path = resolve_binary(exe, &oom);
    if (!path) return oom ? QZ_ERR_NO_MEMORY : QZ_ERR_NOT_FOUND;

    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) {
        free(path);
        return QZ_ERR_IO;
    }

    /* Clear CLOEXEC on child end so it survives execv */
    int fd_flags = fcntl(sv[1], F_GETFD);
    if (fd_flags >= 0)
        fcntl(sv[1], F_SETFD, fd_flags & ~FD_CLOEXEC);

    pid_t pid = fork();
    if (pid < 0) {
        close(sv[0]); close(sv[1]);
        free(path);
        return QZ_ERR_IO;
    }

    if (pid == 0) {
        /* ── Child ── */
        close(sv[0]);
        /* Fixed child channel fd: caller-built argv writes --parent-fd as
         * QZ_IPC_CHANNEL_FD (3), so before exec the child end of the socketpair must be
         * moved onto that fd. dup2 overwrites unconditionally (the child has its own fd
         * table) and clears CLOEXEC automatically; if sv[1] already is the fixed fd,
         * CLOEXEC was cleared above, so just keep it. */
        if (sv[1] != QZ_IPC_CHANNEL_FD) {
            dup2(sv[1], QZ_IPC_CHANNEL_FD);
            close(sv[1]);
        }
        execv(path, argv);
        _exit(127);
    }

    /* ── Parent ── */
    free(path);
    close(sv[1]);
    proc->pid = pid;

    /* uv_pipe_open the parent end */
    uv_loop_t *loop = parent ? RT_LOOP(parent) : uv_default_loop();
    if (uv_pipe_init(loop, &proc->pipe, 0) != 0) {
        close(sv[0]);
        goto kill_fail;
    }
    proc->pipe_inited = 1;   /* mark once inited: free must uv_close this handle */
    /* Outbound spill-buffer flush timer (lossless backpressure). Right after pipe
     * init: qz_proc_free relies on pipe_inited as the invariant "pipe and tx timer
     * are both inited" (both must be uv_close'd; proc memory is freed in the last
     * close callback). If this came after pipe_open, a pipe_open failure would take
     * kill_fail → free, which would uv_close an uninited timer → UB. */
    proc->tx.fd = -1;
    uv_timer_init(loop, &proc->tx.timer);
    if (uv_pipe_open(&proc->pipe, sv[0]) != 0) {
        close(sv[0]);
        goto kill_fail;
    }

    /* ── Startup source over the channel (no temp file). Written here, before
     * the handshake, because the child needs its script *before* it can send
     * its handshake (rt_main.c reads --script-stdin, then handshakes). The
     * socketpair is full-duplex, so parent-writes-then-reads is deadlock-free.
     * Uses the raw sv[0] fd: uv_pipe_open above already took ownership of it
     * for the loop, but the numeric descriptor stays valid until close. */
    /* uv_pipe_open sets the socket nonblocking. Startup frames can be much
     * larger than the socket buffer (the embedded qzc driver is ~10 MB), so
     * use poll(POLLOUT) + a deadline instead of turning the descriptor
     * blocking. A peer that never drains stdin must not pin the host loop. */
    int64_t startup_deadline = qz_now_ms() + QZ_IPC_STARTUP_TIMEOUT_MS;
    if (script_src && script_len > 0) {
        if (qz_ipc_write_frame_deadline(sv[0], (const uint8_t *)script_src,
                                        script_len, startup_deadline) < 0) {
            kill_err = QZ_ERR_TIMEOUT;
            goto kill_fail;
        }
    }
    /* Startup bytecode (binary): written right after the source frame. The child reads
     * one frame per flag (--script-stdin / --bytecode-stdin) in the fixed order
     * "source → bytecode". */
    if (bytecode_src && bytecode_len > 0) {
        if (qz_ipc_write_frame_deadline(sv[0], (const uint8_t *)bytecode_src,
                                        bytecode_len, startup_deadline) < 0) {
            kill_err = QZ_ERR_TIMEOUT;
            goto kill_fail;
        }
    }

    /* ── Handshake (§3.3): child sends first, parent validates, replies ack.
     * Only when require_handshake and role>=0 (the caller wants the qzjs envelope
     * protocol handshake); an arbitrary executable (one that does not speak the
     * envelope protocol) runs directly with require_handshake=0. */
    if (require_handshake && role >= 0) {
        uv_os_fd_t osfd;
        int pfd;
        if (uv_fileno((uv_handle_t *)&proc->pipe, &osfd) == 0)
            pfd = (int)(intptr_t)osfd;
        else {
            pfd = sv[0];
        }

        /* Read child's handshake (5s deadline) */
        int64_t deadline = qz_now_ms() + QZ_IPC_HANDSHAKE_TIMEOUT_MS;
        uint8_t *hs_frame = NULL;
        size_t hs_flen = 0;
        if (qz_ipc_read_frame(pfd, &hs_frame, &hs_flen, deadline) < 0) {
            kill_err = QZ_ERR_TIMEOUT;   /* handshake never arrived in 5s */
            goto kill_fail;
        }

        /* Decode envelope */
        ipc_envelope_view_t view;
        if (ipc_envelope_decode(hs_frame, hs_flen, &view) < 0) {
            free(hs_frame);
            goto kill_fail;
        }

        /* Parse handshake JSON */
        char hs_json[40];
        size_t cp = view.payload_len < sizeof(hs_json) - 1
                      ? view.payload_len : sizeof(hs_json) - 1;
        memcpy(hs_json, view.payload, cp);
        hs_json[cp] = '\0';
        free(hs_frame);

        int hsv = 0, hsrole = 0, hsid = 0;
        if (qz_ipc_parse_handshake(hs_json, &hsv, &hsrole, &hsid) < 0 ||
            hsv != QZ_IPC_PROTO_VERSION ||
            hsrole != role || hsid != id)
            goto kill_fail;

        /* Build + send ack */
        char ack_json[24];
        size_t ack_jlen = qz_ipc_build_ack(ack_json, sizeof ack_json, 1);
        if (ack_jlen == 0) goto kill_fail;

        size_t env_cap = IPC_ENVELOPE_ENCODED_SIZE(ack_jlen);
        uint8_t *env_buf = (uint8_t *)malloc(env_cap);
        if (!env_buf) goto kill_fail;
        size_t env_len = ipc_envelope_encode(env_buf, env_cap,
                                            1, (int32_t)hsid,
                                            IPC_ENV_KIND_CONTROL,
                                            0,
                                            (const uint8_t *)ack_json,
                                            (uint32_t)ack_jlen);
        if (env_len == 0) { free(env_buf); goto kill_fail; }

        if (qz_ipc_write_frame(pfd, env_buf, env_len) < 0) {
            free(env_buf);
            goto kill_fail;
        }
        free(env_buf);
    }

    proc->state = QZ_PROC_RUN;
    return 0;

kill_fail:
    if (proc->pid > 0) {
        int kr = kill(proc->pid, SIGKILL);
        /* Only reap when the child is ours to reap: kill succeeded, or it is
         * already gone (ESRCH → waitpid returns ECHILD immediately). On any
         * other error (EPERM) a blocking waitpid could hang the parent. */
        if (kr == 0 || errno == ESRCH) proc_reap_blocking(proc->pid);
        proc->pid = -1;
    }
    /* Do not uv_close here: the pipe is already on the loop, and the caller's
     * subsequent qz_proc_free will uv_close(proc_on_closed) uniformly and reclaim
     * proc memory asynchronously. A second close would assert. */
    return kill_err;
}

/* ── 3-tier terminate ──
 *
 * KNOWN LIMITATION (I5, design §9.2 deviation, documented): tiers 2 and 3
 * block the CALLING thread — the parent loop thread when invoked from
 * workerTerminate, or the teardown thread at qz_thread_teardown — for up to
 * timeout_ms (default 2s) per hung worker. A worker that ignores
 * CONTROL{shutdown} (deadloop / stuck syscall) therefore freezes the parent
 * loop for up to 2s instead of the design's "one hung worker must not block
 * the whole tree shutdown". Accepted for M-P1 because:
 *   - the graceful path (worker exits on shutdown) completes in ~1ms — the
 *     freeze only materializes for already-broken workers;
 *   - an async tier-2 (uv_timer-driven WNOHANG polling + escalation) reworks
 *     the synchronous terminate contract that qz_worker_terminate and the
 *     teardown loop both rely on, with real lifecycle risk (teardown ordering,
 *     handle close, pid ownership).
 * Revisit in M-P4 if a 2s worst-case freeze is unacceptable for a host.
 * M-P4 (2026-09-14): revisited → DEFERRED. The graceful path completes in
 * ~1ms; only already-broken workers freeze, and the tree-close bound is
 * 2s × hung-workers. Making tier-2 async (uv_timer WNOHANG + escalation)
 * would move pid ownership and proc lifetime across loop ticks while
 * qz_worker_terminate, the teardown chain and qz_proc_free (proc memory
 * freed in the last uv_close callback) all assume "pid reaped when terminate
 * returns" — re-entrancy/double-free risk outweighs the saving. See plan §9.2. */

int qz_proc_terminate(qz_proc_t *proc, int timeout_ms)
{
    if (!proc || proc->pid <= 0) return -1;
    if (timeout_ms <= 0) timeout_ms = QZ_IPC_TERMINATE_TIMEOUT_MS;

    /* Tier 1: CONTROL{shutdown} */
    const char *shutdown_json = "{\"cmd\":\"shutdown\"}";
    size_t slen = strlen(shutdown_json);
    size_t env_cap = IPC_ENVELOPE_ENCODED_SIZE(slen);
    uint8_t *env_buf = (uint8_t *)malloc(env_cap);
    if (env_buf) {
        size_t env_len = ipc_envelope_encode(env_buf, env_cap,
                                            0, (int32_t)proc->id,
                                            IPC_ENV_KIND_CONTROL,
                                            0,
                                            (const uint8_t *)shutdown_json,
                                            (uint32_t)slen);
        if (env_len > 0) {
            uv_os_fd_t osfd;
            if (uv_fileno((uv_handle_t *)&proc->pipe, &osfd) == 0)
                qz_ipc_write_frame((int)(intptr_t)osfd, env_buf, env_len);
        }
        free(env_buf);
    }

    /* Tier 2: poll for exit */
    int64_t deadline = qz_now_ms() + timeout_ms;
    for (;;) {
        int status;
        pid_t r;
        do { r = waitpid(proc->pid, &status, WNOHANG); }
        while (r < 0 && errno == EINTR);
        if (r == proc->pid) {
            proc->pid = -1;
            proc->state = QZ_PROC_DEAD;
            return 0;
        }
        if (r < 0) break;
        if (qz_now_ms() >= deadline) break;
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 10 * 1000000 };
        nanosleep(&ts, NULL);
    }

    /* Tier 3: SIGKILL + reap */
    {
        int kr = kill(proc->pid, SIGKILL);
        if (kr == 0 || errno == ESRCH) proc_reap_blocking(proc->pid);
    }
    proc->pid = -1;
    proc->state = QZ_PROC_DEAD;
    return 0;
}

/* ── Async outbound writes: spill buffer + timer flush ──
 *
 * Backpressure handling for the socketpair channel. The fds are O_NONBLOCK
 * (uv_pipe_open), so a synchronous send() either blocks the single-threaded
 * loop (deadlock when the peer blocks writing the other direction) or returns
 * EAGAIN — and treating EAGAIN as a hard failure SILENTLY DROPS the frame
 * (parent→child and child→parent messages vanish, echo counts never reconcile,
 * and JS awaiting the missing replies hangs forever — the R3/R4 PROCESS hang).
 * Instead, on EAGAIN the frame is appended to an unbounded spill buffer flushed
 * by a 1ms uv_timer while non-empty: lossless, non-blocking, FIFO. The buffer
 * outlives every send(), so there is no libuv write-request lifetime to get
 * wrong (uv_write's request/buffer must outlive the completion callback; a
 * per-message malloc'd buffer freed in write_cb corrupts under load).
 */
static void qz_tx_flush(qz_tx_t *tx)
{
    if (tx->fd < 0 || tx->len == 0) return;
    size_t off = 0;
    while (off < tx->len) {
        ssize_t n = send(tx->fd, tx->buf + off, tx->len - off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            /* ENOBUFS is socket-buffer exhaustion (same as EAGAIN), not a permanent
             * error -- libuv's uv__try_write also treats ENOBUFS as backpressure.
             * Treating it as an error would drop the whole spill buffer:
             * intermittent frame loss under flood → echo counts no longer add up →
             * hang. */
            if (errno == EAGAIN || errno == EWOULDBLOCK ||
                errno == ENOBUFS) break;
            /* EPIPE/ECONNRESET: peer gone — drop the backlog; the read side
             * reports the death via EOF. */
            tx->len = 0;
            break;
        }
        off += (size_t)n;
    }
    if (off > 0) {
        tx->len -= off;
        if (tx->len > 0)
            memmove(tx->buf, tx->buf + off, tx->len);
    }
    if (tx->len == 0 && tx->timer_active) {
        uv_timer_stop(&tx->timer);
        tx->timer_active = 0;
    }
}

static void qz_tx_timer_cb(uv_timer_t *t)
{
    qz_tx_t *tx = (qz_tx_t *)t->data;
    qz_tx_flush(tx);
}

static int qz_tx_send(qz_tx_t *tx, const uint8_t *frame, size_t flen)
{
    if (tx->len + flen > tx->cap) {
        size_t ncap = tx->cap ? tx->cap : 4096;
        while (ncap < tx->len + flen) ncap *= 2;
        uint8_t *nb = (uint8_t *)realloc(tx->buf, ncap);
        if (!nb) return -1;
        tx->buf = nb;
        tx->cap = ncap;
    }
    memcpy(tx->buf + tx->len, frame, flen);
    tx->len += flen;
    qz_tx_flush(tx);
    if (tx->len > 0 && !tx->timer_active) {
        tx->timer.data = tx;
        if (uv_timer_start(&tx->timer, qz_tx_timer_cb, 1, 1) == 0)
            tx->timer_active = 1;
    }
    return 0;
}
/* Encode [4-byte LE len][envelope] and hand to the spill-buffer queue. */
static int proc_frame_send(qz_tx_t *tx,
                           int32_t source, int32_t target, int8_t kind,
                           int32_t corr,
                           const uint8_t *payload, uint32_t payload_len)
{
    size_t env_cap = IPC_ENVELOPE_ENCODED_SIZE(payload_len);
    uint8_t *env_buf = (uint8_t *)malloc(env_cap);
    if (!env_buf) return -1;
    size_t env_len = ipc_envelope_encode(env_buf, env_cap,
                                        source, target, kind,
                                        corr,
                                        payload, payload_len);
    if (env_len == 0 || env_len > 0xFFFFFFFFu - 4u) {
        free(env_buf);
        return -1;
    }
    uint32_t flen = (uint32_t)env_len + 4u;
    uint8_t *frame = (uint8_t *)malloc(flen);
    if (!frame) { free(env_buf); return -1; }
    qz_wr32(frame, (uint32_t)env_len);
    memcpy(frame + 4, env_buf, env_len);
    free(env_buf);
    int rc = qz_tx_send(tx, frame, flen);
    free(frame);
    return rc;
}

int qz_proc_post(qz_proc_t *proc,
                   int32_t source, int32_t target, int8_t kind,
                   int32_t corr,
                   const uint8_t *payload, uint32_t payload_len)
{
    if (!proc || proc->state != QZ_PROC_RUN) return -1;
    if (proc->tx.fd < 0) {
        uv_os_fd_t osfd;
        if (uv_fileno((uv_handle_t *)&proc->pipe, &osfd) < 0) return -1;
        proc->tx.fd = (int)(intptr_t)osfd;
    }
    return proc_frame_send(&proc->tx, source, target, kind,
                           corr,
                           payload, payload_len);
}

/* Host side: M-P2 CONTROL protocol message (source=host 0, target=main RT 1). */
int qz_proc_post_ctl(qz_proc_t *proc, const char *json)
{
    if (!json) return -1;
    return qz_proc_post(proc, QZ_IPC_HOST_ID, QZ_IPC_MAIN_ID,
                          IPC_ENV_KIND_CONTROL,
                          0,
                          (const uint8_t *)json, (uint32_t)strlen(json));
}

/* ── Destroy & Free (libuv-idiomatic self-reclaim) ── */

/* proc embeds two handles (pipe + tx flush timer); qz_proc_free uv_close's both,
 * and proc memory is released only when close_pending reaches zero (the last close
 * callback). If proc were freed right after closing just the pipe, the tx timer's
 * handle_queue node would remain dangling → uv_walk (wait_idle's idle detection)
 * would walk freed memory and SIGSEGV -- the root cause of PROCESS backend crashes
 * under load. */
static void proc_reclaim(qz_proc_t *proc)
{
    if (proc && --proc->close_pending == 0) {
        free(proc->rbuf);
        for (int i = 0; i < proc->n_pre_frames; i++)
            free(proc->pre_frames[i].payload);
        free(proc->pre_frames);
        free(proc);
    }
}

static void proc_on_closed(uv_handle_t *h)   /* pipe's close cb */
{
    proc_reclaim((qz_proc_t *)h->data);
}

static void proc_tx_timer_on_closed(uv_handle_t *h)  /* tx flush timer's close cb */
{
    /* timer.data belongs to qz_tx_timer_cb (qz_tx_t*) and cannot be reused -- use
     * container_of to recover proc from the embedded address. */
    proc_reclaim((qz_proc_t *)((char *)h - offsetof(qz_proc_t, tx.timer)));
}

void qz_proc_destroy(qz_proc_t *proc)
{
    if (!proc) return;
    if (proc->pid > 0) {
        int kr = kill(proc->pid, SIGKILL);
        if (kr == 0 || errno == ESRCH) proc_reap_blocking(proc->pid);
        proc->pid = -1;
    }
    proc->state = QZ_PROC_DEAD;
}

void qz_proc_free(qz_proc_t *proc)
{
    if (!proc || proc->freed) return;   /* idempotent: no double free / second uv_close */
    proc->freed = 1;
    qz_proc_destroy(proc);
    if (proc->tx.timer_active)
        uv_timer_stop(&proc->tx.timer);
    free(proc->tx.buf);
    proc->tx.buf = NULL;
    if (proc->pipe_inited) {
        uv_read_stop((uv_stream_t *)&proc->pipe);
        proc->pipe.data = proc;
        proc->pipe_inited = 0;
        /* libuv pattern: proc memory (holding two handles) is released in the last
         * close callback, only after both handles have been removed from the loop by
         * uv__finish_close. */
        proc->close_pending = 2;
        uv_close((uv_handle_t *)&proc->pipe, proc_on_closed);
        uv_close((uv_handle_t *)&proc->tx.timer, proc_tx_timer_on_closed);
    } else {
        free(proc->rbuf);
        free(proc);
    }
}

/* ── Child-side emit channel (single per process) ── */

static int g_child_fd = -1;
static qz_tx_t g_child_tx;

void qz_ipc_child_set_channel(int fd)
{
    g_child_fd = fd;
}

int qz_ipc_child_channel(void)
{
    return g_child_fd;
}

void qz_ipc_child_tx_init(uv_loop_t *loop, int fd)
{
    g_child_fd = fd;
    memset(&g_child_tx, 0, sizeof(g_child_tx));
    g_child_tx.fd = fd;
    if (uv_timer_init(loop, &g_child_tx.timer) != 0)
        g_child_tx.fd = -1;
}

int qz_ipc_child_emit(int32_t source, int32_t target, int8_t kind,
                        int32_t corr,
                        const uint8_t *payload, uint32_t payload_len)
{
    if (g_child_tx.fd < 0) return -1;
    return proc_frame_send(&g_child_tx, source, target, kind,
                           corr,
                           payload, payload_len);
}

/* ── M-P4 synchronous storage RPC (§10.2): the implementation lives in rt_main.c
 * (which owns the child pipe read state); the libqzjs side dispatches through a
 * function pointer -- the CLI/host process never registers it, so calls return -1
 * (unreachable outside a worker process, isomorphic to set_channel). */
static qz_ipc_storage_sync_fn g_storage_sync = NULL;

void qz_ipc_child_set_storage_sync(qz_ipc_storage_sync_fn fn)
{
    g_storage_sync = fn;
}

int qz_ipc_child_storage_sync(qz_t *rt, const uint8_t *payload,
                                uint32_t payload_len,
                                uint8_t **out_reply, uint32_t *out_reply_len)
{
    if (!g_storage_sync) return -1;
    return g_storage_sync(rt, payload, payload_len, out_reply, out_reply_len);
}

/* Main RT process side: M-P2 CONTROL protocol message (source=main RT 1, target=host 0). */
int qz_ipc_child_emit_ctl(const char *json)
{
    if (!json) return -1;
    return qz_ipc_child_emit(QZ_IPC_MAIN_ID, QZ_IPC_HOST_ID,
                               IPC_ENV_KIND_CONTROL,
                               0,
                               (const uint8_t *)json, (uint32_t)strlen(json));
}

/* ── For M-P4 synchronous storage RPC: synchronous drain/query of the outbound
 * buffer ──
 * child_storage_sync does not run uv_run while waiting (flush timer callbacks only
 * fire inside the loop), so if request frames land in the spill buffer they must be
 * drained on the spot; if still backpressured, fail fast (waiting for the timer would
 * deadlock). */
void qz_ipc_child_tx_flush(void)
{
    qz_tx_flush(&g_child_tx);
}

int qz_ipc_child_tx_pending(void)
{
    return g_child_tx.len > 0;
}
/* ── For M-P4 synchronous storage RPC: blocking whole-frame send ──
 * Async emit (qz_tx_send) puts EAGAIN frames into the spill buffer, drained by a
 * 1ms timer inside uv_run -- but the synchronous RPC wait loop does not run uv_run
 * (that would reenter JS timers), so a large payload (up to ~5MB within quota, far
 * beyond the socket buffer) would sit in the buffer forever. This function: first
 * poll(POLLOUT)-drains the spill buffer (preserving FIFO order), then sends the
 * complete frame with a direct poll+send loop; parent process dead (POLLHUP/EOF) →
 * returns -1 (§9.4: the caller triggers the orphan-suicide path). */
int qz_ipc_child_emit_sync(int32_t source, int32_t target, int8_t kind,
                             int32_t corr,
                             const uint8_t *payload, uint32_t payload_len)
{
    if (g_child_tx.fd < 0) return -1;
    int fd = g_child_tx.fd;

    /* Drain the existing spill buffer (first-in first-out) */
    for (;;) {
        struct pollfd pfd = { .fd = fd, .events = POLLOUT };
        int pr = poll(&pfd, 1, 200);
        if (pr < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (pr == 0) continue;
        if (pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) return -1;
        qz_tx_flush(&g_child_tx);
        if (g_child_tx.len == 0) break;
    }

    size_t env_cap = IPC_ENVELOPE_ENCODED_SIZE(payload_len);
    uint8_t *env_buf = (uint8_t *)malloc(env_cap);
    if (!env_buf) return -1;
    size_t env_len = ipc_envelope_encode(env_buf, env_cap,
                                         source, target, kind,
                                         corr,
                                         payload, payload_len);
    if (env_len == 0 || env_len > 0xFFFFFFFFu - 4u) {
        free(env_buf);
        return -1;
    }
    uint32_t flen = (uint32_t)env_len + 4u;
    uint8_t *frame = (uint8_t *)malloc(flen);
    if (!frame) { free(env_buf); return -1; }
    qz_wr32(frame, (uint32_t)env_len);
    memcpy(frame + 4, env_buf, env_len);
    free(env_buf);

    size_t off = 0;
    int rc = 0;
    while (off < flen) {
        struct pollfd pfd = { .fd = fd, .events = POLLOUT };
        int pr = poll(&pfd, 1, 200);
        if (pr < 0) {
            if (errno == EINTR) continue;
            rc = -1;
            break;
        }
        if (pr == 0) continue;
        if (pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) { rc = -1; break; }
        ssize_t n = send(fd, frame + off, flen - off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == ENOBUFS)
                continue;
            rc = -1;
            break;
        }
        off += (size_t)n;
    }
    free(frame);
    return rc;
}

qz_proc_t *qz_proc_new(void)
{
    return (qz_proc_t *)calloc(1, sizeof(qz_proc_t));
}

/* ── Async read loop: inbound envelopes → parent msgq ── */

static void proc_alloc_cb(uv_handle_t *h, size_t suggested, uv_buf_t *buf)
{
    (void)h; (void)suggested;
    buf->base = (char *)malloc(QZ_IPC_READ_BUF_SIZE);
    buf->len = buf->base ? QZ_IPC_READ_BUF_SIZE : 0;
}

static void proc_peer_dead(qz_proc_t *proc)
{
    proc->state = QZ_PROC_DEAD;
    if (proc->pid > 0) {
        int status;
        pid_t r;
        do { r = waitpid(proc->pid, &status, WNOHANG); }
        while (r < 0 && errno == EINTR);
        if (r == proc->pid) {
            proc->pid = -1;
        } else if (r == 0) {
            int kr = kill(proc->pid, SIGKILL);
            if (kr == 0 || errno == ESRCH) proc_reap_blocking(proc->pid);
            proc->pid = -1;   /* ECHILD -- already reaped elsewhere */
        }
    }
    if (proc->msg_cb)
        proc->msg_cb(proc->msg_user, 0, 0, 0, NULL, 0);  /* EOF notification (JS-managed) */
}

static void proc_process_rx(qz_proc_t *proc)
{
    qz_t *parent = (qz_t *)proc->parent_rt;
    for (;;) {
        if (proc->frame_len == 0) {
            if (proc->rbuf_len < 4) return;
            proc->frame_len = qz_rd32(proc->rbuf);
            proc->rbuf_len -= 4;
            if (proc->rbuf_len > 0)
                memmove(proc->rbuf, proc->rbuf + 4, proc->rbuf_len);
            if (proc->frame_len > 256u * 1024 * 1024) {
                /* protocol error → treat as peer death (reap + release slot) */
                proc_peer_dead(proc);
                return;
            }
        }
        if (proc->rbuf_len < proc->frame_len) return;

        if (proc->frame_len > 0) {
            ipc_envelope_view_t view;
            if (ipc_envelope_decode(proc->rbuf, proc->frame_len, &view) == 0) {
                /* CTL-1 (§2.2): command-class CONTROL envelopes are tree-routed at this
                 * node (worker receipts upward / commands downward) and never reach the
                 * JS layer; system-level CONTROL (handshake/idle/shutdown) and non-CONTROL
                 * frames go through msg_cb / msgq as before. */
                int ctl_routed = 0;
                if (view.kind == IPC_ENV_KIND_CONTROL &&
                    view.payload_len > 0) {
                    int cval = 0;
                    qz_ipc_ctl_kind_t ck =
                        qz_ipc_ctl_classify(view.payload, view.payload_len,
                                              &cval);
                    if (ck == QZ_IPC_CTL_PONG || ck == QZ_IPC_CTL_PFAIL) {
                        /* Cross-level frames (qz_ping_path family): a PONG with tp is a
                         * pass-through marker → forwarded up this node's parent channel
                         * (corr/payload preserved, envelope source = this node's slot);
                         * pfail (an intermediate node's forward-failure receipt) likewise
                         * goes straight up. A PONG without tp is the direct reply of a
                         * single-hop qz_proc_ping → intercepted and stored into
                         * proc->pong_seq (c734194d: a PONG on the host main RT channel
                         * with ctl_route_id==0 must go through msg_cb, otherwise hijacking
                         * the host's PONG makes it time out forever). */
                        int32_t tp[QZ_SELF_PATH_MAX];
                        int tpn = (ck == QZ_IPC_CTL_PONG)
                                      ? qz_ipc_ping_tp(view.payload,
                                                         view.payload_len,
                                                         tp,
                                                         QZ_SELF_PATH_MAX)
                                      : 1;
                        if (proc->ctl_route_id > 0 &&
                            (ck == QZ_IPC_CTL_PFAIL || tpn > 0)) {
                            qz_ipc_child_emit(proc->ctl_route_id, 0,
                                                IPC_ENV_KIND_CONTROL,
                                                view.corr,
                                                view.payload,
                                                view.payload_len);
                            ctl_routed = 1;
                        } else if (proc->ctl_route_id > 0 &&
                                   ck == QZ_IPC_CTL_PONG) {
                            __atomic_store_n(&proc->pong_seq,
                                             (int32_t)view.corr,
                                             __ATOMIC_RELEASE);
                            ctl_routed = 1;
                        }
                        /* ctl_route_id==0 (host main RT channel): never intercept
                         * PONG/pfail → hand to msg_cb (host_proc_msg_cb fills in
                         * rt->pong_seq/ping_fail) -- guard regression 3e733e12. */
                    } else if (proc->ctl_route_id > 0 &&
                               ck == QZ_IPC_CTL_NONE) {
                        qz_control_route((qz_t *)proc->parent_rt,
                                           proc->ctl_route_id, view.source,
                                           view.target, view.payload,
                                           view.payload_len);
                        ctl_routed = 1;
                    }
                }
                if (!ctl_routed && proc->msg_cb) {
                    /* JS-managed mode: envelope decoded → direct callback (bridge.c's
                     * pal.processOnMessage consumer). payload points inside rbuf and
                     * is invalid after the callback returns, so JS_Call must copy it to
                     * an ArrayBuffer synchronously. */
                    proc->msg_cb(proc->msg_user, view.kind, view.source,
                                 view.corr,
                                 view.payload, view.payload_len);
                } else if (!ctl_routed) {
                    int flags =
                        view.kind == IPC_ENV_KIND_CONTROL
                            ? QZ_MSG_FLAG_CONTROL
                            : (view.kind == IPC_ENV_KIND_PORT_TRANSFER
                                   ? QZ_MSG_FLAG_PORT_TRANSFER : 0);
                    if (parent && parent->magic == QZ_MAGIC) {
                        qz_msg_push(parent, (const char *)view.payload,
                                      view.payload_len, proc->id, flags);
                        uv_async_send(&parent->wake);
                    }
                }
            }
        }
        proc->rbuf_len -= proc->frame_len;
        if (proc->rbuf_len > 0)
            memmove(proc->rbuf, proc->rbuf + proc->frame_len, proc->rbuf_len);
        proc->frame_len = 0;
    }
}

static void proc_read_cb(uv_stream_t *s, ssize_t nread, const uv_buf_t *buf)
{
    qz_proc_t *proc = (qz_proc_t *)s->data;
    if (!proc) return;

    if (nread < 0) {
        /* EOF → peer dead (§9.3/§9.4): reap + release slot. JS error event is
         * M-P4. */
        free(buf->base);
        proc_peer_dead(proc);
        return;
    }
    if (nread == 0) { free(buf->base); return; }   /* EAGAIN */

    size_t need = proc->rbuf_len + (size_t)nread;
    if (need > proc->rbuf_cap) {
        size_t ncap = proc->rbuf_cap ? proc->rbuf_cap : 4096;
        while (ncap < need) ncap *= 2;
        uint8_t *nb = (uint8_t *)realloc(proc->rbuf, ncap);
        if (!nb) {
            free(buf->base);
            proc_peer_dead(proc);
            return;
        }
        proc->rbuf = nb;
        proc->rbuf_cap = ncap;
    }
    memcpy(proc->rbuf + proc->rbuf_len, buf->base, (size_t)nread);
    proc->rbuf_len += (size_t)nread;
    free(buf->base);
    proc_process_rx(proc);
}

void qz_proc_start_read(qz_proc_t *proc)
{
    if (!proc || proc->state != QZ_PROC_RUN) return;
    proc->pipe.data = proc;
    uv_read_start((uv_stream_t *)&proc->pipe, proc_alloc_cb, proc_read_cb);
}

void qz_proc_start_read_cb(qz_proc_t *proc, qz_proc_msg_cb_t cb,
                             void *user_data)
{
    if (!proc || proc->state != QZ_PROC_RUN) return;
    proc->msg_cb = cb;
    proc->msg_user = user_data;
    proc->pipe.data = proc;
    uv_read_start((uv_stream_t *)&proc->pipe, proc_alloc_cb, proc_read_cb);

    /* Replay pre-ready frames staged during create (FIFO order, ahead of later read
     * callback frames). The replay calls cb directly (the read callback is registered
     * but there are no new frames right now: all runs sequentially on the host thread). */
    for (int i = 0; i < proc->n_pre_frames; i++) {
        struct qz_proc_pre_frame *pf = &proc->pre_frames[i];
        cb(user_data, pf->kind, pf->source, pf->corr, pf->payload, pf->len);
        free(pf->payload);
    }
    free(proc->pre_frames);
    proc->pre_frames = NULL;
    proc->n_pre_frames = 0;
    proc->cap_pre_frames = 0;
}

/* Host-side second half of the create handshake (ISOLATED): see the comment at the
 * declaration in ipc_process.h. Same raw-fd path as the spawn handshake (uv_read_start
 * is not registered yet, so frames cannot race the read callback for bytes). */
int qz_proc_wait_ready_raw(qz_proc_t *proc, int64_t deadline_ms, int *out_ok)
{
    if (!proc || proc->state != QZ_PROC_RUN || !out_ok) return -1;
    uv_os_fd_t osfd;
    if (uv_fileno((uv_handle_t *)&proc->pipe, &osfd) != 0) return -1;

    /* Consume frames in a loop until CONTROL{ready}: the main RT initial script's
     * top-level postMessage lands on the channel before ready (eval precedes emit
     * ready), so those pre-ready frames are staged in proc->pre_frames and replayed in
     * FIFO order once qz_proc_start_read_cb registers the read callback. */
    for (;;) {
        uint8_t *frame = NULL;
        size_t flen = 0;
        if (qz_ipc_read_frame((int)(intptr_t)osfd, &frame, &flen,
                              deadline_ms) < 0)
            return -1;

        ipc_envelope_view_t view;
        if (ipc_envelope_decode(frame, flen, &view) < 0) {
            free(frame);
            return -1;
        }
        if (view.kind == IPC_ENV_KIND_CONTROL) {
            int val = 0;
            if (qz_ipc_ctl_classify(view.payload, view.payload_len,
                                      &val) == QZ_IPC_CTL_READY) {
                free(frame);
                *out_ok = val;
                return 0;
            }
        }
        if (proc->n_pre_frames >= QZ_PROC_PRE_FRAMES_MAX) {
            free(frame);
            return -1;   /* protocol anomaly: too many frames piled up before ready = explicit failure (§5.3) */
        }
        if (proc->n_pre_frames >= proc->cap_pre_frames) {
            int cap = proc->cap_pre_frames ? proc->cap_pre_frames * 2 : 8;
            void *p = realloc(proc->pre_frames, (size_t)cap * sizeof(*proc->pre_frames));
            if (!p) { free(frame); return -1; }
            proc->pre_frames = p;
            proc->cap_pre_frames = cap;
        }
        uint8_t *copy = (uint8_t *)malloc(view.payload_len ? view.payload_len : 1);
        if (!copy) { free(frame); return -1; }
        if (view.payload_len) memcpy(copy, view.payload, view.payload_len);
        struct qz_proc_pre_frame *pf =
            &proc->pre_frames[proc->n_pre_frames++];
        pf->kind = view.kind;
        pf->source = view.source;
        pf->corr = view.corr;
        pf->len = view.payload_len;
        pf->payload = copy;
        free(frame);
    }
}

/* Idle exemption check for always-active IPC pipes (spawn layering Phase C + M-P2):
 *   - the pipe of a JS-managed process worker handle (pal.processSpawn) stays open for
 *     the child's lifetime -- the host script must still be able to judge idle exit
 *     while a process worker is alive;
 *   - the host channel read pipe (parent-fd) of the M-P2 main RT process is likewise
 *     always active -- without the exemption the main RT would never judge itself idle
 *     in its own event loop, and CONTROL{idle} would never arrive.
 * Replaces qz_worker_is_proc_handle, removed with the C-layer process worker split. */
int qz_proc_handle_is_pipe(qz_t *rt, uv_handle_t *h)
{
    if (!rt || !h) return 0;
    if (rt->ipc_channel_pipe && (uv_handle_t *)rt->ipc_channel_pipe == h)
        return 1;
    for (int i = 0; i < QZ_MAX_PROC_HANDLES; i++) {
        qz_proc_handle_t *ph = &rt->proc_handles[i];
        if (ph->live && ph->proc && (uv_handle_t *)&ph->proc->pipe == h)
            return 1;
    }
    return 0;
}

/* ── Liveness ping (worker process→sub worker, mirrors qz_ping in rt_host.c) ──
 * Send CONTROL{"qzjs":1,"ping":seq} (corr = seq, no schema breakage) → block waiting
 * for the PONG the sub worker's C read callback sends back directly (bypassing
 * JS/msgq -- pong latency reflects the peer uv loop's health). While waiting, uv read
 * callbacks do not run (we are on the JS synchronous call stack), so this function
 * drives poll+recv itself: received bytes accumulate in the rbuf and are parsed frame
 * by frame, PONG is paired by corr (pong_seq is filled in), non-PONG frames stay in
 * rbuf untouched for the read callback to consume normally on its next activity (no
 * JS reentry, zero frame loss). POLLHUP/read==0 = peer dead → -1 (EOF path). Single
 * flight: at most one ping per proc at a time (JS calls are synchronous, no
 * concurrency, no locking needed). */
int qz_proc_ping(qz_proc_t *proc, int32_t timeout_ms)
{
    if (!proc || proc->state != QZ_PROC_RUN) return -1;
    uv_os_fd_t osfd;
    if (uv_fileno((uv_handle_t *)&proc->pipe, &osfd) < 0) return -1;
    int fd = (int)(intptr_t)osfd;

    int32_t seq = __atomic_add_fetch(&proc->ping_seq, 1, __ATOMIC_ACQ_REL);
    if (qz_proc_post(proc, 0, (int32_t)proc->id, IPC_ENV_KIND_CONTROL,
                       seq,
                       (const uint8_t *)QZ_IPC_CTL_PING_MSG,
                       (uint32_t)(sizeof QZ_IPC_CTL_PING_MSG - 1)) < 0)
        return -1;

    int64_t deadline = qz_now_ms() + timeout_ms;
    uint8_t chunk[4096];
    for (;;) {
        if (__atomic_load_n(&proc->pong_seq, __ATOMIC_ACQUIRE) >= seq)
            return 0;   /* PONG hit within the deadline = peer loop responsive */
        int64_t remain = deadline - qz_now_ms();
        if (remain <= 0) return 1;   /* timeout = peer loop blocked */
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, (int)(remain > 100 ? 100 : remain));
        if (pr < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) {
            /* There may be residual data before HUP: try one read as usual, and only
             * declare death if nothing comes. */
            if (!(pfd.revents & POLLIN)) return -1;
        }
        if (pfd.revents & POLLIN) {
            ssize_t n = read(fd, chunk, sizeof chunk);
            if (n < 0) {
                if (errno == EINTR || errno == EAGAIN) continue;
                return -1;
            }
            if (n == 0) return -1;   /* EOF = peer dead */
            /* Feed the rbuf accumulator and parse frame by frame (same logic as
             * proc_process_rx, just inlined for this wait window -- PONG fills in
             * pong_seq, non-PONG frames stay in rbuf). */
            size_t need = proc->rbuf_len + (size_t)n;
            if (need > proc->rbuf_cap) {
                size_t ncap = proc->rbuf_cap ? proc->rbuf_cap : 4096;
                while (ncap < need) ncap *= 2;
                uint8_t *nb = (uint8_t *)realloc(proc->rbuf, ncap);
                if (!nb) return -1;
                proc->rbuf = nb;
                proc->rbuf_cap = ncap;
            }
            memcpy(proc->rbuf + proc->rbuf_len, chunk, (size_t)n);
            proc->rbuf_len += (size_t)n;
            for (;;) {
                if (proc->frame_len == 0) {
                    if (proc->rbuf_len < 4) break;
                    proc->frame_len = qz_rd32(proc->rbuf);
                    proc->rbuf_len -= 4;
                    if (proc->rbuf_len > 0)
                        memmove(proc->rbuf, proc->rbuf + 4, proc->rbuf_len);
                    if (proc->frame_len > 256u * 1024 * 1024) {
                        /* Same as proc_process_rx: a protocol error is treated
                         * as peer death (reap + release slot), so a garbage
                         * frame_len cannot wedge the channel. */
                        proc_peer_dead(proc);
                        return -1;
                    }
                }
                if (proc->rbuf_len < proc->frame_len) break;
                if (proc->frame_len > 0) {
                    ipc_envelope_view_t v;
                    int is_pong = 0;
                    if (ipc_envelope_decode(proc->rbuf, proc->frame_len,
                                            &v) == 0 &&
                        v.kind == IPC_ENV_KIND_CONTROL && v.payload_len > 0) {
                        int pv = 0;
                        if (qz_ipc_ctl_classify(v.payload, v.payload_len,
                                                  &pv) == QZ_IPC_CTL_PONG)
                            is_pong = 1;
                    }
                    if (!is_pong) {
                        /* Keep non-PONG frames in rbuf (frame_len not reset):
                         * the read callback consumes them as complete frames on
                         * its next activity -- the ping wait window never
                         * swallows application frames (MESSAGE/STORAGE/CONTROL
                         * commands), zero loss. */
                        break;
                    }
                    __atomic_store_n(&proc->pong_seq, (int32_t)v.corr,
                                     __ATOMIC_RELEASE);
                }
                proc->rbuf_len -= proc->frame_len;
                if (proc->rbuf_len > 0)
                    memmove(proc->rbuf,
                            proc->rbuf + proc->frame_len, proc->rbuf_len);
                proc->frame_len = 0;
                }
            continue;
        }
        sched_yield();
    }
}
