/*
 * Leak probe for the CTL-2 local endpoint + target_path forwarding (ASAN/LSan only)
 *
 * Why it is needed: in test_nested_e2e.sh, `ctl --target-path` goes exactly through
 * qz_control_endpoint_cmd's path-forward early return, and that path once failed to
 * free(buf) / free(correl). ASAN never reported it because the e2e script takes the
 * host down with kill -TERM -- LSan only checks in the atexit of a normal exit, and
 * dying on a signal produces no report at all. "The test did not report it" is not
 * "there is no leak". This probe creates its own runtime, acts as the client, and
 * **returns normally**, so the leak check really runs.
 *
 * How it proves the probe really reaches the branch under test (otherwise "nothing
 * ran" is also green): the criterion is **the same command giving different results
 * on two paths** --
 *   A without target_path -> hits local, JS evaluation succeeds -> receipt ok:true;
 *   B with target_path=[1001,1001] (deeper than this node) -> §8.2 forwarding, posted
 *     to a nonexistent slot -> nobody executes it -> receipt TIMEOUT.
 * A succeeding while B times out proves target_path really diverted the command away
 * from local, i.e. that early return was entered. Asserting only "the receipt carries
 * my correl" is not enough: the local path also registers a receipt and also produces
 * a TIMEOUT carrying the correl -- under that assertion, removing target_path would
 * still leave the probe green.
 *
 * Two more necessary conditions:
 *   - the socket path carries the pid and is unlinked before create (the library does
 *     not unlink explicit paths; a fixed global name would collide with concurrent
 *     jobs on the same machine);
 *   - waiting for the receipt uses poll with a 10s bound, never a bare read -- the
 *     receipt is backfilled by a reaper after 5s, and if that chain breaks a bare read
 *     blocks forever, while this step has no outer timeout in the asan job.
 */
#include <qzjs/qzjs.h>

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
#define ENDPOINT_FMT "/tmp/qzjs-ctlprobe-%d.sock"

static void nap_ms(int ms) {
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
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
        done += (size_t)w;   /* a short write must be finished; testing only < 0 is wrong */
    }
    return 0;
}

/* Read one newline-framed receipt; reading without a bound is wrong (see the file header). */
static int read_receipt(int fd, char *out, size_t cap) {
    struct pollfd pfd = { .fd = fd, .events = POLLIN };
    int pr = poll(&pfd, 1, 10000);
    if (pr <= 0 || !(pfd.revents & POLLIN)) return -1;
    ssize_t n = read(fd, out, cap - 1);
    if (n <= 0) return -1;
    out[n] = '\0';
    return 0;
}

int main(void) {
    char path[108];
    snprintf(path, sizeof path, ENDPOINT_FMT, (int)getpid());
    unlink(path);   /* socket file left behind by a previous kill/crash */

    /* setInterval keeps mainRT alive; otherwise it goes idle and exits, taking the endpoint with it. */
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = "setInterval(function () {}, 1000);";
    cfg.control_plane = QZ_CONTROL_LOCAL;
    cfg.control_pipe_path = path;
    qz_t *rt = qz_create(&cfg);
    if (!rt) { fprintf(stderr, "probe: qz_create failed\n"); return 1; }

    for (int i = 0; i < 100 && access(path, F_OK) != 0; i++) nap_ms(20);
    if (access(path, F_OK) != 0) {
        fprintf(stderr, "probe: endpoint not created at %s\n", path);
        qz_destroy(rt);
        return 1;
    }

    char buf[512];
    int rc = 0;

    /* A: local hit -- should execute successfully. */
    {
        int fd = connect_endpoint(path);
        if (fd < 0) { perror("connect"); rc = 1; goto out; }
        const char *cmd =
            "{\"op\":\"eval\",\"correl\":\"probe-local\",\"script\":\"'local-ok'\"}\n";
        if (send_all(fd, cmd) != 0 || read_receipt(fd, buf, sizeof buf) != 0) {
            fprintf(stderr, "probe: local command got no receipt\n");
            close(fd); rc = 1; goto out;
        }
        close(fd);
        if (!strstr(buf, "\"ok\":true") || !strstr(buf, "probe-local")) {
            fprintf(stderr, "probe: local command should have succeeded, got: %s\n", buf);
            rc = 1; goto out;
        }
        printf("[A] local hit -> ok:true (baseline holds)\n");
    }

    /* B: with target_path -> §8.2 forwarding, posted to a nonexistent slot -> nobody executes it -> TIMEOUT.
     * A succeeding while B times out is positive evidence that the command really left the local path. */
    {
        int fd = connect_endpoint(path);
        if (fd < 0) { perror("connect"); rc = 1; goto out; }
        const char *cmd =
            "{\"op\":\"eval\",\"correl\":\"probe-1\",\"target_path\":[1001,1001],"
            "\"script\":\"'probe'\"}\n";
        if (send_all(fd, cmd) != 0 || read_receipt(fd, buf, sizeof buf) != 0) {
            fprintf(stderr,
                    "probe: forwarded command got no receipt within 10s — "
                    "path-forward path not exercised, leak check proves nothing\n");
            close(fd); rc = 1; goto out;
        }
        close(fd);
        if (!strstr(buf, "probe-1")) {
            fprintf(stderr, "probe: receipt does not carry our correl: %s\n", buf);
            rc = 1; goto out;
        }
        if (strstr(buf, "\"ok\":true")) {
            fprintf(stderr,
                    "probe: forwarded command succeeded — target_path did NOT divert "
                    "it, so the forward path was not exercised: %s\n", buf);
            rc = 1; goto out;
        }
        printf("[B] with target_path -> %s (diverted from local, the forward branch was really entered)\n", buf);
    }

out:
    unlink(path);
    qz_destroy(rt);
    if (rc == 0) printf("probe: forward branch proven reached, LSan check follows\n");
    return rc;   /* normal exit -> LSan's atexit check runs */
}
