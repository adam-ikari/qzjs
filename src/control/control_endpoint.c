/*
 * qzjs Control Plane -- local endpoint (CTL-2, §2.3)
 *
 * With config.control_plane=LOCAL the runtime listens on a local uv_pipe
 * (AF_UNIX): an external controller (qzjs-ctl) connects and sends JSON "one
 * command per line", and receipts are written back to the same connection paired
 * by correl. The endpoint is only a producer -- received bytes go through the same
 * qz_control_sink entry, no second execution path is introduced (registration/
 * dispatch/receipt mechanics are shared with qz_control).
 *
 * Authentication (§4.2): the unix pipe file permissions are the authentication --
 * socket 0600 plus SO_PEERCRED verifying the peer uid matches the owner; a connect
 * from another uid is dropped. The first version has no token, no ACL.
 *
 * Design: docs/plans/2026-09-04-control-plane-design.md §2.3, §4.2, §6 CTL-2.
 * Compiled only in real libuv builds (mock builds have no uv_pipe; see CMakeLists).
 */

#include "base/qz_rt.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/stat.h>

/* struct ucred / SO_PEERCRED is a Linux kernel ABI. <sys/socket.h> exposes that
 * struct only under _GNU_SOURCE, and this project compiles with _POSIX_C_SOURCE
 * (strict C99), so it is declared locally per the kernel ABI (stable layout; the
 * endpoint is Linux-only anyway, §7). */
#ifndef SO_PEERCRED
#define SO_PEERCRED 17
#endif
struct qz_peercred {
    pid_t pid;
    uid_t uid;
    gid_t gid;
};

/* Sequence for default endpoint paths (unique within the process, for
 * /tmp/qzjs-<pid>-<n>.ctl). */
static unsigned g_ctl_seq;

struct qz_ctl_conn_s {
    uv_pipe_t pipe;
    qz_t   *rt;
    char     *buf;              /* accumulator for newline-delimited framing */
    size_t    len;
    size_t    cap;
    int       closed;
    struct qz_ctl_conn_s *next;
};

/* ── Receipt write-back (loop thread exclusive) ── */

static void conn_write_cb(uv_write_t *req, int status)
{
    QZ_UNUSED(status);
    free(req->data);            /* uv_buf_t.base (malloc'd buffer) */
    free(req);
}

void qz_ctl_conn_write(void *conn_v, const char *json, size_t len)
{
    struct qz_ctl_conn_s *c = (struct qz_ctl_conn_s *)conn_v;
    if (!c || c->closed || !json) return;
    char *out = (char *)malloc(len + 2);
    if (!out) return;
    memcpy(out, json, len);
    out[len] = '\n';            /* newline framing: one receipt per line */
    uv_write_t *req = (uv_write_t *)malloc(sizeof *req);
    if (!req) { free(out); return; }
    req->data = out;
    uv_buf_t b = uv_buf_init(out, (unsigned)(len + 1));
    if (uv_write(req, (uv_stream_t *)&c->pipe, &b, 1, conn_write_cb) != 0) {
        free(out);
        free(req);
    }
}

/* ── Connection lifecycle ── */

static void conn_unlink(qz_t *rt, struct qz_ctl_conn_s *c)
{
    struct qz_ctl_conn_s **pp = &rt->ctl_conns;
    while (*pp) {
        if (*pp == c) { *pp = c->next; return; }
        pp = &(*pp)->next;
    }
}

static void conn_close_cb(uv_handle_t *h)
{
    struct qz_ctl_conn_s *c = (struct qz_ctl_conn_s *)h->data;
    free(c->buf);
    free(c);
}

static void conn_close(struct qz_ctl_conn_s *c)
{
    if (c->closed) return;
    c->closed = 1;
    uv_read_stop((uv_stream_t *)&c->pipe);
    /* Clear its outstanding receipt entries: a dangling entry sink would make
     * receipt writes a UAF. */
    qz_ctl_conn_drop(c->rt, c);
    conn_unlink(c->rt, c);
    c->pipe.data = c;
    uv_close((uv_handle_t *)&c->pipe, conn_close_cb);
}

static void conn_alloc_cb(uv_handle_t *h, size_t suggested, uv_buf_t *b)
{
    QZ_UNUSED(h);
    size_t n = suggested > 0 ? suggested : 4096;
    b->base = (char *)malloc(n);
    b->len = b->base ? (unsigned)n : 0;
}

static void conn_read_cb(uv_stream_t *s, ssize_t nread, const uv_buf_t *b)
{
    struct qz_ctl_conn_s *c = (struct qz_ctl_conn_s *)s->data;
    if (nread < 0) {            /* EOF/error: the client disconnected */
        free(b->base);
        conn_close(c);
        return;
    }
    if (nread == 0) { free(b->base); return; }

    size_t need = c->len + (size_t)nread;
    if (need > c->cap) {
        size_t ncap = c->cap ? c->cap : 4096;
        while (ncap < need) ncap *= 2;
        char *nb = (char *)realloc(c->buf, ncap);
        if (!nb) { free(b->base); conn_close(c); return; }
        c->buf = nb;
        c->cap = ncap;
    }
    memcpy(c->buf + c->len, b->base, (size_t)nread);
    c->len += (size_t)nread;
    free(b->base);

    /* Newline framing: complete lines → the endpoint command entry (same execution
     * path + target tree routing). */
    size_t start = 0;
    for (size_t i = 0; i < c->len; i++) {
        if (c->buf[i] != '\n') continue;
        size_t llen = i - start;
        if (llen > 0) {
            /* Rejections (missing correl / reserved namespace) must say
             * something, never be swallowed silently. The sibling branch in the
             * same file writes a NOT_FOUND receipt for "no such target", which
             * contradicts this; and "no receipt, no error frame, connection stays
             * open" is exactly the silent failure this batch of changes aims to
             * eliminate -- the client would just wait for its own timeout.
             *
             * Frames are sent only for the **dedicated reject codes** (-2 missing
             * correl / -3 reserved namespace). Other non-zero codes are not
             * rejections: ctl_forward in path forwarding also returns -1 for "no
             * such slot", and that route already replies NOT_FOUND inside
             * qz_control_endpoint_cmd (see control.c), so another frame here would
             * be misleading.
             *
             * Two rules, both learned from real failures:
             *  · **No trailing \n**. qz_ctl_conn_write unconditionally appends a
             *    \n (newline framing). Another one in the literal creates an extra
             *    **empty frame**, which a line-framing client reads as a zero-length
             *    frame and then json.loads("") throws. The NOT_FOUND frame in
             *    control.c uses snprintf without a trailing newline for this reason.
             *  · **Pure ASCII, and the JSON escaping levels must be right**. In C
             *    source \" puts a bare " in the string, which truncates the error
             *    string when spliced into JSON -- the whole frame becomes invalid
             *    JSON and the client gets a parse error instead of the diagnostic
             *    (this is exactly what the first version got wrong: json.loads failed
             *    at column 53). An embedded quote is written \\\" in C, i.e. \" at
             *    the JSON level. Non-ASCII (em-dash) is replaced with ASCII too: raw
             *    UTF-8 is legal in a JSON string, but a peer decoding as Latin-1 sees
             *    mojibake.
             *  · -3's correl is available (control.c validates it non-empty first,
             *    then checks the namespace), so it is taken through the correl_out
             *    out-param and echoed in the frame; -2 has none, so the frame writes
             *    "correl":null, letting the client tell "this frame has no pairing
             *    key" apart from "this frame is malformed". */
            char *rej_correl = NULL;
            int r = qz_control_endpoint_cmd(c->rt, c->buf + start, llen, c,
                                             &rej_correl);
            if (r == -2) {
                static const char kNoCorrel[] =
                    "{\"ctl\":true,\"ok\":false,"
                    "\"error\":\"missing correl: it is the only key a receipt can "
                    "be paired on, so this command is rejected\","
                    "\"correl\":null,\"code\":\"INVALID_ARG\"}";
                qz_ctl_conn_write(c, kNoCorrel, sizeof kNoCorrel - 1);
            } else if (r == -3) {
                static const char kReserved[] =
                    "{\"ctl\":true,\"ok\":false,"
                    "\"error\":\"rejected: a numeric \\\"qzjs\\\" key is the "
                    "channel layer's reserved namespace for system CONTROL\","
                    "\"correl\":\"%s\",\"code\":\"INVALID_ARG\"}";
                char buf[512];
                int n = snprintf(buf, sizeof buf, kReserved,
                                 rej_correl ? rej_correl : "");
                if (n > 0 && (size_t)n < sizeof buf)
                    qz_ctl_conn_write(c, buf, (size_t)n);
                else
                    fprintf(stderr, "qzjs: reserved-ns receipt does not fit "
                                    "(correl len=%zu)\n",
                            rej_correl ? strlen(rej_correl) : (size_t)0);
            } else if (r == -4) {
                /* The command never entered the queue ⇒ no receipt will come.
                 * Saying nothing leaves the client waiting for its timeout. Same
                 * class of problem as "forward failure replies NOT_FOUND": earlier
                 * this was fully silent for -1, so within the same function a
                 * forward failure had a receipt but an enqueue failure had none. */
                static const char kEnq[] =
                    "{\"ctl\":true,\"ok\":false,"
                    "\"error\":\"command could not be enqueued; no receipt will "
                    "come for it\",\"code\":\"INTERNAL\"}";
                qz_ctl_conn_write(c, kEnq, sizeof kEnq - 1);
            } else if (r == -5) {
                /* Forwarding failed: the NOT_FOUND frame was already written by
                 * qz_control_endpoint_cmd. */
            } else if (r != 0) {
                /* The rest (-1: bad rt/magic, control_plane not LOCAL, malloc
                 * failure). It must speak up too: sibling branches in this file
                 * never stay silent, there is no reason for an exception here. */
                static const char kInternal[] =
                    "{\"ctl\":true,\"ok\":false,"
                    "\"error\":\"control command could not be accepted\","
                    "\"code\":\"INTERNAL\"}";
                qz_ctl_conn_write(c, kInternal, sizeof kInternal - 1);
            }
            free(rej_correl);
        }
        start = i + 1;
    }
    if (start > 0) {
        memmove(c->buf, c->buf + start, c->len - start);
        c->len -= start;
    }
}

/* ── Accepting connections (loop thread) ── */

static int conn_peer_uid(uv_pipe_t *p, uid_t *out)
{
    uv_os_fd_t fd;
    if (uv_fileno((uv_handle_t *)p, &fd) != 0) return -1;
    struct qz_peercred cred;
    socklen_t cl = (socklen_t)sizeof cred;
    if (getsockopt((int)(intptr_t)fd, SOL_SOCKET, SO_PEERCRED, &cred, &cl) != 0)
        return -1;
    *out = cred.uid;
    return 0;
}

static void listener_cb(uv_stream_t *s, int status)
{
    qz_t *rt = (qz_t *)s->data;
    if (status != 0) return;

    struct qz_ctl_conn_s *c =
        (struct qz_ctl_conn_s *)calloc(1, sizeof *c);
    if (!c) return;
    c->rt = rt;
    if (uv_pipe_init(&rt->loop, &c->pipe, 0) != 0) { free(c); return; }
    c->pipe.data = c;

    if (uv_accept(s, (uv_stream_t *)&c->pipe) != 0) {
        uv_close((uv_handle_t *)&c->pipe, conn_close_cb);
        return;
    }
    /* Authentication: the SO_PEERCRED uid must match the endpoint owner, otherwise
     * drop it (§4.2). */
    uid_t puid = (uid_t)-1;
    if (conn_peer_uid(&c->pipe, &puid) != 0 || puid != getuid()) {
        uv_close((uv_handle_t *)&c->pipe, conn_close_cb);
        return;
    }
    c->next = rt->ctl_conns;
    rt->ctl_conns = c;
    uv_read_start((uv_stream_t *)&c->pipe, conn_alloc_cb, conn_read_cb);
}

/* ── Endpoint lifecycle ── */

int qz_ctl_endpoint_init(qz_t *rt)
{
    if (!rt) return -1;
    const char *cfg = rt->config.control_pipe_path;
    int defaulted = (!cfg || !cfg[0]);
    char path[256];
    if (defaulted)
        snprintf(path, sizeof path, "/tmp/qzjs-%ld-%u.ctl", (long)getpid(),
                 __atomic_add_fetch(&g_ctl_seq, 1, __ATOMIC_RELAXED));
    else
        snprintf(path, sizeof path, "%s", cfg);

    /* For default paths, clean up the socket left by a previous crash (bind returns
     * EADDRINUSE on an existing path); explicit paths are the caller's to manage,
     * an automatic unlink would delete someone else's endpoint. */
    if (defaulted) unlink(path);

    rt->ctl_pipe_path = strdup(path);
    if (!rt->ctl_pipe_path) return -1;

    if (uv_pipe_init(&rt->loop, &rt->ctl_listener, 0) != 0) {
        free(rt->ctl_pipe_path);
        rt->ctl_pipe_path = NULL;
        return -1;
    }
    rt->ctl_listener.data = rt;
    if (uv_pipe_bind(&rt->ctl_listener, path) != 0) goto fail;
    /* Endpoint permissions 0600: unix pipe permissions are the authentication (§4.2). */
    if (chmod(path, 0600) != 0) goto fail;
    if (uv_listen((uv_stream_t *)&rt->ctl_listener, 16, listener_cb) != 0)
        goto fail;
    rt->ctl_listener_active = 1;
    return 0;

fail:
    uv_close((uv_handle_t *)&rt->ctl_listener, NULL);   /* embedded in rt, nothing to free */
    unlink(path);
    free(rt->ctl_pipe_path);
    rt->ctl_pipe_path = NULL;
    return -1;
}

void qz_ctl_endpoint_close(qz_t *rt)
{
    if (!rt) return;
    struct qz_ctl_conn_s *c = rt->ctl_conns;
    rt->ctl_conns = NULL;
    while (c) {
        struct qz_ctl_conn_s *next = c->next;
        if (!c->closed) {
            c->closed = 1;
            uv_read_stop((uv_stream_t *)&c->pipe);
            qz_ctl_conn_drop(rt, c);
            c->pipe.data = c;
            uv_close((uv_handle_t *)&c->pipe, conn_close_cb);
        }
        c = next;
    }
    if (rt->ctl_listener_active) {
        rt->ctl_listener_active = 0;
        uv_close((uv_handle_t *)&rt->ctl_listener, NULL);
    }
    if (rt->ctl_pipe_path) {
        unlink(rt->ctl_pipe_path);
        free(rt->ctl_pipe_path);
        rt->ctl_pipe_path = NULL;
    }
}

int qz_ctl_endpoint_owns(qz_t *rt, void *h)
{
    if (!rt || !h) return 0;
    if (rt->ctl_listener_active && h == (void *)&rt->ctl_listener) return 1;
    for (struct qz_ctl_conn_s *c = rt->ctl_conns; c; c = c->next)
        if (h == (void *)&c->pipe) return 1;
    return 0;
}
