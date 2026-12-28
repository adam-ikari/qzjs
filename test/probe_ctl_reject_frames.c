/*
 * Frame-level probe of the CTL-2 endpoint's **reject path**: every received frame is
 * parsed with a real JSON parser.
 *
 * Why a real parser is mandatory: this batch added two rejection reply frames to the
 * endpoint (missing correl / reserved namespace), and the first version's -3 frame was
 * **invalid JSON** -- writing \"qzjs\" in C source only puts a bare quote into the
 * string, and splicing it into JSON truncated the error string at column 53. The whole
 * frame was unreadable by machine, so clients got a parse exception instead of a
 * diagnostic. And `qzjs-ctl` never noticed: ctl_cli.c judges success with
 * `strstr(resp, "\"ok\":true")`, without parsing JSON at all. Assertions written with
 * strstr can never catch "invalid JSON" -- so here every frame is cJSON_Parse'd and a
 * parse failure turns red.
 *
 * It also pins three more issues of the same origin (all hit by the first version):
 *   - the frame must **not** end with \n itself: qz_ctl_conn_write unconditionally
 *     appends one, producing an extra **empty frame** that a line-framing client reads
 *     as a zero-length frame and then json.loads("") throws on. -> assert that no
 *     extra bytes remain on the connection after reading the expected frame.
 *   - forwarding path to a nonexistent slot must reply NOT_FOUND **on the spot**: the
 *     first version just did `return rc`, with neither ctl_unregister (the receipt
 *     entry lingered until the timeout reaper) nor any receipt, so the client waited
 *     for the timeout.
 *   - `interrupt` without correl must still take effect: it is the only command not
 *     relying on receipt pairing, and the correl guard used to run before the atomic
 *     flag was set -- i.e. "no correl, not even the flag gets set".
 *
 * The criterion is "one command per connection", which also makes "no extra bytes
 * after reading" decidable.
 * Diagnostic only, not part of ctest (it needs a real ISOLATED/THREAD runtime for the
 * endpoint to exist).
 */

#include <qzjs/qzjs.h>

#include "cJSON.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

/* The buffer must be <= sizeof(sun.sun_path) (108), or snprintf into sun_path trips
 * -Werror=format-truncation. */
#define ENDPOINT_FMT "/tmp/qzjs-ctlreject-%d.sock"

static int g_fail;

static void nap_ms(int ms) {
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static void fail(const char *what, const char *detail) {
    fprintf(stderr, "FAIL %s: %s\n", what, detail);
    g_fail = 1;
}

static int connect_endpoint(const char *path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int send_all(int fd, const char *s) {
    size_t len = strlen(s), done = 0;
    while (done < len) {
        ssize_t w = write(fd, s + done, len - done);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        done += (size_t)w;
    }
    return 0;
}

/* Read one frame (up to \n), and report how many extra bytes may sit after it in out. */
static int read_frame(int fd, char *out, size_t cap, int wait_ms,
                      int *extra_bytes) {
    size_t used = 0;
    *extra_bytes = -1;
    for (;;) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, wait_ms);
        if (pr <= 0 || !(pfd.revents & POLLIN)) return used ? 0 : -1;
        if (used + 1 >= cap) return -1;
        /* Must read **byte by byte**. It used to do one read() taking everything and
         * returning at the first \n: two frames written in the same tick (NOT_FOUND +
         * INTERNAL) arrived in one read into the buffer, and the caller only saw up to
         * the first \n -- the tail was consumed, so the later "any extra bytes after
         * reading?" check could **never see the second frame**. That is why the "non-path
         * remote returns two frames" negative control was once green. */
        ssize_t n = read(fd, out + used, 1);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return used ? 0 : -1;      /* peer closed */
        used += 1;
        out[used] = '\0';
        if (memchr(out, '\n', used)) return 0;   /* one frame complete */
    }
}

/* Send one command, read one frame, check it item by item. label is only for locating errors. */
/* want_correl non-NULL = the frame must echo **that** correl (compare the concrete value, not just "non-empty":
 * clients pair by correl, and a wrong correl is as useless as none -- the first version only checked non-empty,
 * so a negative control that replaced the echo with any string stayed green). NULL = the frame should have no usable correl. */
static void expect_frame(const char *path, const char *label, const char *cmd,
                         const char *want_code, const char *want_correl,
                         int allow_extra_bytes) {
    char raw[1024];
    int extra = -1;
    int fd = connect_endpoint(path);
    if (fd < 0) { fail(label, "connect failed"); return; }
    if (send_all(fd, cmd) != 0) { fail(label, "write failed"); close(fd); return; }
    if (read_frame(fd, raw, sizeof raw, 3000, &extra) != 0) {
        fail(label, "no frame within 3s (silent failure -- exactly the shape to eliminate)");
        close(fd);
        return;
    }
    /* Note: close must come **after** the "extra bytes" check below. It used to come first, so that check
     * ran on an already closed fd -- poll only returns POLLNVAL, `revents & POLLIN` is always false and
     * `fd >= 0` always true, so the whole block was dead code: adding the trailing \n back to the frame
     * would still leave the probe green. Yet it is the only assertion for "a trailing \n produces an extra
     * empty frame". */
    if (raw[0] == '\0' || raw[0] == '\n') {
        fail(label, "got an **empty frame** (the frame ends with an extra \\n, and qz_ctl_conn_write appends another)");
        close(fd);
        return;
    }

    /* Key point: a real parser must accept it. */
    cJSON *j = cJSON_Parse(raw);
    if (!j) {
        char why[256];
        snprintf(why, sizeof why, "invalid JSON, the client gets a parse exception instead of a diagnostic: %.180s",
                 raw);
        fail(label, why);
        close(fd);
        return;
    }
    cJSON *code = cJSON_GetObjectItemCaseSensitive(j, "code");
    cJSON *ok = cJSON_GetObjectItemCaseSensitive(j, "ok");
    if (!cJSON_IsString(code) || !code->valuestring) {
        fail(label, "frame has no string code field");
        cJSON_Delete(j);
        close(fd);
        return;
    }
    if (strcmp(code->valuestring, want_code) != 0) {
        char why[256];
        snprintf(why, sizeof why, "code expected %s, got %s: %.140s", want_code,
                 code->valuestring, raw);
        fail(label, why);
        cJSON_Delete(j);
        close(fd);
        return;
    }
    if (!cJSON_IsFalse(ok)) {
        fail(label, "ok field is not false (a reject/failure frame must say ok:false explicitly)");
        cJSON_Delete(j);
        close(fd);
        return;
    }
    if (want_correl) {
        cJSON *co = cJSON_GetObjectItemCaseSensitive(j, "correl");
        if (!cJSON_IsString(co) || !co->valuestring) {
            fail(label, "frame has no string correl field (client cannot pair it)");
        } else if (strcmp(co->valuestring, want_correl) != 0) {
            char why[256];
            snprintf(why, sizeof why, "correl expected %s, got %s", want_correl,
                     co->valuestring);
            fail(label, why);
        }
    } else {
        /* The missing-correl case: the field must be explicitly null rather than omitted --
         * omission leaves the client unable to tell "no pairing key in this frame" from
         * "this frame is malformed". */
        cJSON *co = cJSON_GetObjectItemCaseSensitive(j, "correl");
        if (!cJSON_IsNull(co)) {
            fail(label, "a frame missing correl should carry \"correl\":null, but does not");
        }
    }
    cJSON_Delete(j);

    if (!allow_extra_bytes) {
        /* Wait a little longer for any other bytes. This is how an empty frame gets caught. */
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        if (poll(&pfd, 1, 200) > 0 && (pfd.revents & POLLIN)) {
            char junk[512];
            ssize_t n = read(fd, junk, sizeof junk - 1);
            if (n > 0) {
                junk[n] = '\0';
                char why[512];
                snprintf(why, sizeof why,
                         "there are still %zd bytes on the connection after the expected frame (multiple frames for one command, or an empty frame caused by a trailing \\n): %.180s", n, junk);
                fail(label, why);
            }
        }
    }
    close(fd);
    printf("  ok  %-22s code=%s\n", label, want_code);
}

int main(void) {
    char path[108];
    snprintf(path, sizeof path, ENDPOINT_FMT, (int)getpid());
    unlink(path);

    /* setInterval keeps mainRT alive, or it goes idle and exits, taking the endpoint with it. */
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = "setInterval(function () {}, 1000);";
    cfg.control_plane = QZ_CONTROL_LOCAL;
    cfg.control_pipe_path = path;
    qz_t *rt = qz_create(&cfg);
    if (!rt) { fprintf(stderr, "FAIL: qz_create failed\n"); return 1; }

    for (int i = 0; i < 100 && access(path, F_OK) != 0; i++) nap_ms(20);
    if (access(path, F_OK) != 0) {
        fprintf(stderr, "FAIL: endpoint was not created at %s\n", path);
        qz_destroy(rt);
        return 1;
    }

    /* 1. missing correl -> -2 -> INVALID_ARG, correl explicitly null (nothing to echo). */
    expect_frame(path, "missing correl", "{\"op\":\"eval\",\"script\":\"'x'\"}\n",
                 "INVALID_ARG", NULL, 0);

    /* 2. has correl but uses the reserved numeric qzjs namespace -> -3 -> INVALID_ARG.
     *    The first version emitted **invalid JSON** for this frame (a bare quote truncated
     *    the error string), so only cJSON_Parse catches it here.
     *    want_correl_echo=1: this command's correl is available (it is validated non-empty
     *    first, then the namespace is judged), and the protocol pairs by correl -- a
     *    rejection receipt without correl is useless to the client. */
    expect_frame(path, "reserved namespace",
                 "{\"op\":\"eval\",\"correl\":\"rev3\",\"qzjs\":1,"
                 "\"script\":\"'x'\"}\n",
                 "INVALID_ARG", "rev3", 0);

    /* 3. target_path points at a nonexistent slot -> NOT_FOUND on the spot (with correl,
     *    pairable), not a wait until the 5s TIMEOUT. */
    expect_frame(path, "forward to no such slot",
                 "{\"op\":\"eval\",\"correl\":\"nf1\","
                 "\"target_path\":[1001,1001],\"script\":\"'x'\"}\n",
                 "NOT_FOUND", "nf1", 0);

    /* 3b. a non-path remote target (target, not target_path) at a nonexistent slot: likewise
     * NOT_FOUND on the spot, and **only that one frame**. This pins S2: the branch used to
     * `return rc` (= -1) after writing NOT_FOUND, so the endpoint's fallback branch sent an
     * extra INTERNAL frame -- the client got two frames for one command, while the contract
     * table says -5 means "already written, do not send another". */
    expect_frame(path, "non-path remote no such slot",
                 "{\"op\":\"eval\",\"correl\":\"np1\",\"target\":9999,"
                 "\"script\":\"'x'\"}\n",
                 "NOT_FOUND", "np1", 0);

    /* 4. interrupt without correl: must not be rejected, and **must produce no frame itself**.
     *
     *    This assertion has two halves, both required:
     *      (a) not rejected -- a following normal command must still answer ok:true.
     *      (b) no orphan receipt with correl="" -- the entire reason the "correl required"
     *          guard exists. If interrupt without correl kept going (registering an
     *          empty-key entry + enqueueing), dispatch's interrupt branch would send a
     *          correl="" receipt into the host mailbox. Only (a) was checked earlier:
     *          (b) was actually broken then, yet the probe stayed green.
     *    Criterion for (b): drain the mailbox completely, then wait a while (past the
     *    reaper's reap period); **no frame may appear** in the meantime. */
    {
        char raw[1024];
        int extra = -1;
        int fd = connect_endpoint(path);
        if (fd < 0) {
            fail("interrupt no correl", "connect failed");
        } else {
            if (send_all(fd, "{\"op\":\"interrupt\"}\n") != 0)
                fail("interrupt no correl", "write failed");
            /* interrupt should reply with nothing; the 800ms window exists to catch its frame. */
            if (read_frame(fd, raw, sizeof raw, 800, &extra) == 0) {
                char why[256];
                snprintf(why, sizeof why,
                         "interrupt should produce no receipt, but got a frame: %.140s", raw);
                fail("interrupt no correl", why);
            }
            close(fd);

            /* A following normal command still gets a receipt -> interrupt did not break the runtime. */
            fd = connect_endpoint(path);
            if (fd < 0) {
                fail("interrupt no correl", "second connect failed");
            } else {
                if (send_all(fd, "{\"op\":\"eval\",\"correl\":\"ok1\","
                                  "\"script\":\"'fine'\"}\n") != 0 ||
                    read_frame(fd, raw, sizeof raw, 3000, &extra) != 0) {
                    fail("interrupt no correl",
                         "following normal command got no receipt (did interrupt break the connection/runtime?)");
                } else {
                    cJSON *j = cJSON_Parse(raw);
                    cJSON *ok = j ? cJSON_GetObjectItemCaseSensitive(j, "ok") : NULL;
                    if (!j || !cJSON_IsTrue(ok))
                        fail("interrupt no correl",
                             "following command did not reply ok:true (interrupt was treated as a rejection)");
                    else
                        printf("  ok  %-22s not rejected, no orphan receipt\n",
                               "interrupt no correl");
                    if (j) cJSON_Delete(j);
                }
                close(fd);
            }
        }
    }

    unlink(path);
    qz_destroy(rt);
    if (g_fail) {
        fprintf(stderr, "probe: %d mismatch(es)\n", g_fail);
        return 1;
    }
    printf("probe: every reject-path frame is valid and pairable\n");
    return 0;
}
