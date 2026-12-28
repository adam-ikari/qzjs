/*
 * qzjs - M-P7 mailbox e2e (direct coverage gate after the host contract flip)
 *
 * Real qz_full link, real ISOLATED backend: this harness is the host - zero
 * callbacks, zero libuv dependency; every outbound message is consumed from
 * the per-rt mailbox via qz_recv_message.
 * Coverage assertions (mode -> number):
 *   basic   1) owner-thread qz_ping needs no driver (host drives nothing)
 *           2) 2000-frame flood (with 16KB frames forcing spill) mailbox FIFO lossless
 *           3) box clean after qz_wait_idle (no residue on recv(0) after drain) + wait_idle idempotent
 *   crash   4) kill -9 main RT: after wait_idle returns and before free, first recv is the error frame
 *           (timing = harness-level re-proof of the mp4 CLI stderr gate)
 *   hung    5) SIGSTOP freezes main RT: qz_destroy wall clock <= 3000ms (in-library graceful tier is
 *   2000ms; the old 6000 budget was 3x that, i.e. letting a whole tier regress while still green) - three-tier termination of the freeze
 *           runs on the library host-side thread, the calling thread only joins (I5(2) revival clause)
 *   replay  6) pre-ready top-level frames are in the box before qz_create returns (obtained on first
 *           drain, FIFO order preserved); qz_post_message from inside the create thread is safe
 *           (H1 tripwire: wake must be initialized before the read callback - reversed order crashes)
 *   fd      7) qz_message_fd readable hint + three-step consumption protocol termination +
 *           publish-before-signal lost-wakeup immunity (all 200 frames under concurrent stress received)
 *   dual    8) two instances have independent mailboxes/fds: interleaved floods keep their own FIFO,
 *           no cross-box crosstalk, both instances ping without a driver, torn down one after the other
 *
 * Usage: qz_mp7_mailbox_e2e <basic|crash|hung|replay|fd|dual>
 * Exit code: 0 = all assertions of that mode passed; non-0 = failure (stderr carries diagnostics).
 */

#include <qzjs/qzjs.h>

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void nap_ms(uint64_t ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

/* -- JS main scripts (echo seq; alive variant keeps running for crash/hung) -- */
static const char *kScriptEcho =
    "onmessage = function (e) { postMessage({ seq: e.data.n }); };\n";
static const char *kScriptEchoAlive =
    "onmessage = function (e) { postMessage({ seq: e.data.n }); };\n"
    "setInterval(function () {}, 50);\n";
/* 6: top-level postMessage lands on the channel before ready (pre-ready frames),
 * onmessage echoes an ack. Send 3 in a row: with only 1, "replay reversed" is
 * fully equivalent to a correct implementation and FIFO reversal goes undetected. */
static const char *kScriptReplay =
    "onmessage = function (e) { postMessage({ ack: e.data.n }); };\n"
    "postMessage({ pre: 1 });\n"
    "postMessage({ pre: 2 });\n"
    "postMessage({ pre: 3 });\n";
/* 8: pong bypass frames carry no id, so they do not disturb FIFO expectations. */
static const char *kScriptJobEcho =
    "onmessage = function (e) {\n"
    "  if (e.data.pong !== undefined) postMessage({ pong: e.data.pong });\n"
    "  else postMessage({ id: e.data.id });\n"
    "};\n";

/* Take one message (recv polls/wakes internally); returns 0 on success (json/len out params), 1 on timeout, -1 on error. */
static int take(qz_t *rt, char **json, size_t *len, int timeout_ms) {
    return qz_recv_message(rt, json, len, timeout_ms);
}

/* Post must check the return value. qz_post_message fails for only two reasons (OOM / invalid
 * length), and neither should be swallowed: when the message is not sent at all, this harness
 * shows symptoms like "did not receive all N" or "poll never became readable" - read as FIFO /
 * spill / lost-wakeup problems while the real cause is a failed post. Rather than make people
 * guess from symptoms, name it on the spot. Returns 0 on success, -1 on failure (diagnostic already printed). */
static int post(qz_t *rt, const char *json, size_t len) {
    if (qz_post_message(rt, json, len) == 0) return 0;
    fprintf(stderr, "[harness] qz_post_message failed (len=%zu, OOM or bad length)\n",
            len);
    return -1;
}

static long parse_field(const char *json, const char *key) {
    const char *p = strstr(json, key);
    return p ? strtol(p + strlen(key), NULL, 10) : -1;
}

/* Pop one message and account it against the expected field. Returns 0 = taken, 1 = box empty.
 * A frame with no expected field at all (v < 0) also counts as bad - silently freeing it
 * would dismantle the "box clean" gate: content that should have been consumed at the C layer
 * must turn the test red once it leaks into the host mailbox, not pass unnoticed. */
static int account_take(qz_t *rt, const char *key, long *expected,
                        long *got, long *bad, int timeout_ms) {
    char *json = NULL; size_t len = 0;
    if (take(rt, &json, &len, timeout_ms) != 0) return 1;
    long v = parse_field(json, key);
    if (v < 0) (*bad)++;
    else if (v != (*expected)++) (*bad)++;
    (*got)++;
    qz_free_message(json);
    return 0;
}

/* -- killer helper thread: pgrep -P <host pid> -x qzjs-rt, kill <sig> each -- */
typedef struct { int sig; } killer_arg_t;

static void *killer_thread(void *arg) {
    killer_arg_t *ka = (killer_arg_t *)arg;
    /* Wait for the child to *actually* appear instead of assuming a fixed sleep is enough.
     * A fixed sleep may land before spawn on an ASAN runner or a container with slow /proc,
     * so the kill spins idle and the three-tier termination path is never triggered - a
     * smaller dt is then a false pass, not a pass.
     * Note the pid must be spliced in with getpid(): it was once written as
     * system("... -P $$ ..."), and $$ inside the /bin/sh started by system() is the *subshell's
     * own* pid, which never matches this process's children, so this wait burned its whole
     * upper bound (3s) every time and dragged the kill to the edge of the main thread's
     * evidence budget - measured, it turned the hung mode red outright.
     * Nor is "wait until the main thread enters destroy" needed: the order now is that the
     * main thread waits for T evidence first and only starts timing destroy once it holds,
     * so the sooner the killer kills, the better. */
    char waitcmd[128];
    snprintf(waitcmd, sizeof waitcmd, "pgrep -P %d -x qzjs-rt >/dev/null 2>&1",
             (int)getpid());
    for (int i = 0; i < 300; i++) {          /* at most 3s */
        if (system(waitcmd) == 0) break;
        nap_ms(10);
    }
    char cmd[160];
    snprintf(cmd, sizeof cmd,
             "for p in $(pgrep -P %d -x qzjs-rt); do kill -%d $p; done",
             (int)getpid(), ka->sig);
    int rc = system(cmd);
    (void)rc;
    return NULL;
}

static pthread_t killer_start(int sig) {
    static killer_arg_t ka;   /* single flight: one killer per mode, lives until join */
    ka.sig = sig;
    pthread_t t;
    pthread_create(&t, NULL, killer_thread, &ka);
    return t;
}

/* procfs availability: /proc may not be mounted in a container. Missing is not an assertion
 * failure but "this assertion cannot be tested here", and the two must be distinguishable,
 * otherwise mode_hung goes red with "main RT not in T (state=?)" - a red unrelated to the
 * logic under test, purely the environment. (pgrep also depends on procfs.) */
static int procfs_available(void) {
    return access("/proc/self/stat", R_OK) == 0;
}

/* Current state of the main RT child (/proc/<pid>/stat field 3); returns 0 if unavailable. */
static int child_rt_state(char *out_state) {
    char cmd[128];
    snprintf(cmd, sizeof cmd, "pgrep -P %d -x qzjs-rt", (int)getpid());
    FILE *fp = popen(cmd, "r");
    if (!fp) return 0;
    int pid = 0;
    if (fscanf(fp, "%d", &pid) != 1) pid = 0;
    pclose(fp);
    if (pid <= 0) return 0;
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/stat", pid);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char buf[512];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    if (!n) return 0;
    buf[n] = '\0';
    char *rp = strrchr(buf, ')');   /* comm may contain spaces, so take the fields after the last ')' */
    if (!rp || rp[1] != ' ' || !rp[2]) return 0;
    *out_state = rp[2];
    return 1;
}

/* Wait for the main RT to enter state T (stopped), bounded. Returns 1 = confirmed, 0 = timed out.
 * Waiting beats a fixed sleep: the margin of a fixed 500ms is all fork/system IO, which easily
 * goes to zero on an ASAN runner, and then the test goes red in the name of the environment. */
static int await_child_stopped(char *out_state, int budget_ms) {
    uint64_t deadline = now_ms() + (uint64_t)budget_ms;
    char st = '?';
    for (;;) {
        if (child_rt_state(&st) && st == 'T') { *out_state = st; return 1; }
        if (now_ms() >= deadline) { *out_state = st; return 0; }
        nap_ms(20);
    }
}

/* -- 1/2/3 basic -- */
static int mode_basic(void) {
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = kScriptEcho;
    qz_t *rt = qz_create(&cfg);
    if (!rt) { fprintf(stderr, "[basic] qz_create failed\n"); return 1; }

    /* 1) owner thread pings directly: nothing drives the host side, we just wait for the library thread's PONG */
    if (qz_ping(rt, 2000) != 0) {
        fprintf(stderr, "[basic] 1) driverless qz_ping failed (library host-side thread not responding?)\n");
        return 1;
    }
    printf("[basic] ok 1: qz_ping returned 0 on a zero-driver host thread (library thread self-driven)\n");

    /* 1b box clean: the ping receipt must be consumed in place at the C layer and never leak
     * into the host mailbox (a leak proves system-level CONTROL was not intercepted in the rt_main read callback). */
    {
        char *j = NULL; size_t l = 0;
        if (take(rt, &j, &l, 0) == 0) {
            fprintf(stderr, "[basic] 1b mailbox not empty after ping (receipt leaked into box): %s\n", j);
            qz_free_message(j);
            return 1;
        }
    }
    printf("[basic] ok 1b: ping receipt did not enter host mailbox (box clean)\n");

    /* 2) flood 2000: one ~16KB frame every 100 messages to force tx spill */
    static char big[16 * 1024 + 64];
    for (int i = 0; i < 2000; i++) {
        if (i % 100 == 99) {
            char *p = big;
            p += sprintf(p, "{\"n\":%d,\"pad\":\"", i);
            memset(p, 'x', 16 * 1024); p += 16 * 1024;
            *p++ = '"'; *p++ = '}'; *p = '\0';
            if (post(rt, big, strlen(big)) != 0) return 1;
        } else {
            char small[64];
            int n = sprintf(small, "{\"n\":%d}", i);
            if (post(rt, small, (size_t)n) != 0) return 1;
        }
    }
    long expected = 0, got = 0, bad = 0;
    uint64_t deadline = now_ms() + 20000;
    while (got < 2000 && now_ms() < deadline) {
        if (account_take(rt, "\"seq\":", &expected, &got, &bad,
                         (int)(deadline - now_ms())) != 0)
            break;
    }
    if (got < 2000 || bad) {
        fprintf(stderr, "[basic] 2) flood incomplete/out of order: got=%ld bad=%ld\n", got, bad);
        return 1;
    }
    printf("[basic] ok 2: 2000 frames (with big-frame spill) mailbox FIFO lossless\n");

    /* 3) box clean after wait_idle + idempotency */
    qz_wait_idle(rt);
    qz_wait_idle(rt);
    char *json = NULL; size_t len = 0;
    if (take(rt, &json, &len, 0) == 0) {
        fprintf(stderr, "[basic] 3) residual message still in box after wait_idle: %s\n", json);
        qz_free_message(json);
        return 1;
    }
    qz_free(rt);   /* wait_idle already tore down the runtime: only free the instance (contract forbids another qz_destroy) */
    printf("[basic] ok 3: no mailbox residue after qz_wait_idle (second call idempotent)\n");

    /* 4) missed-drain leak policy (ASAN gate capture point): if the host tears down with
     * messages left unrecv'd in the box, the library must drain and release those unconsumed
     * nodes in teardown - a missed recv must not become a memory leak. Create residue: post two
     * messages so the JS echoes land in the box, witness "arrived" via fd poll but never recv,
     * then qz_destroy (full teardown). */
    qz_config_t cfg2;
    qz_config_init(&cfg2);
    cfg2.initial_script = kScriptEcho;
    qz_t *rt2 = qz_create(&cfg2);
    if (!rt2) { fprintf(stderr, "[basic] 4) qz_create(rt2) failed\n"); return 1; }
    if (post(rt2, "{\"n\":1}", 7) != 0) return 1;
    if (post(rt2, "{\"n\":2}", 7) != 0) return 1;
    int fd2 = qz_message_fd(rt2);
    struct pollfd pfd = { .fd = fd2, .events = POLLIN };
    if (fd2 < 0 || poll(&pfd, 1, 2000) <= 0) {
        fprintf(stderr, "[basic] 4) residual echoes did not land in box (fd=%d)\n", fd2);
        qz_destroy(rt2);
        return 1;
    }
    /* never recv - tear down directly; teardown must release the two unconsumed nodes in the box */
    qz_destroy(rt2);
    printf("[basic] ok 4: unconsumed residue drained by qz_destroy teardown (missed recv leaks nothing)\n");
    return 0;
}

/* -- 4 crash: kill -9 the main RT; first recv after wait_idle is the error frame -- */
static int mode_crash(void) {
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = kScriptEchoAlive;
    qz_t *rt = qz_create(&cfg);
    if (!rt) { fprintf(stderr, "[crash] qz_create failed\n"); return 1; }

    /* channel alive first: one round trip proves the crash has not happened yet */
    if (post(rt, "{\"n\":1}", 7) != 0) return 1;
    char *json = NULL; size_t len = 0;
    if (take(rt, &json, &len, 2000) != 0) {
        fprintf(stderr, "[crash] warm-up round trip failed (channel not alive?)\n");
        return 1;
    }
    qz_free_message(json);

    pthread_t t = killer_start(9);
    qz_wait_idle(rt);            /* EOF -> host-side thread reaps the main RT itself; caller thread just waits for it to settle */
    pthread_join(t, NULL);

    /* I4 timing gate: after wait_idle returns and before free, the error frame must already
     * be in the box. timeout=0 asserts that determinism: wait_idle's join is synchronized with
     * host-side thread termination, so enqueueing (ordering G: enqueue first, set
     * shutting_down after) necessarily happens before it returns. Writing 2000ms would only
     * prove "arrives within 2 seconds" and would let through any refactor that defers
     * enqueueing past wait_idle (async/timer delivery). */
    json = NULL;
    if (take(rt, &json, &len, 0) != 0 ||
        !strstr(json, "\"type\":\"error\"") ||
        !strstr(json, "main-runtime-process-exited-unexpectedly")) {
        fprintf(stderr, "[crash] 4) no error frame on recv after wait_idle (got=%s)\n",
                json ? json : "<none>");
        if (json) qz_free_message(json);
        return 1;
    }
    qz_free_message(json);
    qz_free(rt);
    printf("[crash] ok 4: kill -9 main RT -> first recv after wait_idle returns is the error frame\n");
    return 0;
}

/* -- 5 hung: SIGSTOP freezes the main RT, destroy wall-clock budget (freeze handled on the library host-side thread) -- */
static int mode_hung(void) {
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = kScriptEchoAlive;
    qz_t *rt = qz_create(&cfg);
    if (!rt) { fprintf(stderr, "[hung] qz_create failed\n"); return 1; }

    if (!procfs_available()) {
        fprintf(stderr, "[hung] SKIP 5: /proc unavailable, cannot verify SIGSTOP took effect"
                        " (not an assertion failure: this assertion cannot be tested in this environment)\n");
        qz_destroy(rt);
        return 77;
    }

    pthread_t t = killer_start(19);   /* SIGSTOP: no graceful response -> three-tier escalation */

    /* Witness that SIGSTOP really took effect: the killer does "bounded wait for the child
     * to appear + system(pgrep)" and could still land after destroy - then the three-tier
     * termination path was never triggered and a small dt is a false pass, not a pass.
     * Evidence must hold first, then timing starts: this used to be "sleep 500ms + check
     * once", and that fixed sleep's margin is all fork/system IO, which easily goes to zero
     * on an ASAN runner. */
    char st = '?';
    int stopped = await_child_stopped(&st, 3000);
    if (!stopped)
        fprintf(stderr, "[hung] 5) main RT did not enter T (stopped) state (last state read=%c,"
                        " or child not visible): SIGSTOP did not take effect, this mode does not pass\n", st);

    uint64_t t0 = now_ms();
    qz_destroy(rt);                    /* caller thread only flags+joins; the freeze is handled on the library thread */
    uint64_t dt = now_ms() - t0;
    pthread_join(t, NULL);

    if (!stopped) return 1;
    /* Budget tightened from 6000 to 3000: the in-library graceful tier of three-tier
     * termination is QZ_IPC_TERMINATE_TIMEOUT_MS = 2000ms (ipc_process.h); 6000 was 3x that,
     * meaning the ladder could degrade to ~5.5s and still be green - this assertion proves
     * "does not hang", not "ladder intact". 3000 = 2000 + 50% margin: enough slack for
     * Python/signal-forwarding scheduling, yet no longer able to mask a whole tier of
     * regression. */
    if (dt > 3000) {
        fprintf(stderr, "[hung] 5) destroy took %llu ms (budget 3000; in-library graceful "
                        "tier is 2000ms, the old 6000 budget allowed 3x regression)\n",
                (unsigned long long)dt);
        return 1;
    }
    printf("[hung] ok 5: destroy of a frozen main RT finished in %llu ms (three-tier termination on library thread)\n",
           (unsigned long long)dt);
    return 0;
}

/* -- 6 replay: pre-ready frames in box before create returns + posting back is safe (H1) -- */
static int mode_replay(void) {
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = kScriptReplay;
    qz_t *rt = qz_create(&cfg);
    if (!rt) { fprintf(stderr, "[replay] qz_create failed\n"); return 1; }

    /* First drain (timeout 0, pure polling) yields the three pre-ready frames = already
     * enqueued inside create, in order 1->2->3 (a single-frame assertion cannot detect replay
     * reversing FIFO). */
    char *json = NULL; size_t len = 0;
    for (long want = 1; want <= 3; want++) {
        json = NULL;
        if (take(rt, &json, &len, 0) != 0 ||
            parse_field(json, "\"pre\":") != want) {
            fprintf(stderr, "[replay] 6a pre-ready frame %ld missing/out of order (got=%s)\n",
                    want, json ? json : "<none>");
            if (json) qz_free_message(json);
            return 1;
        }
        qz_free_message(json);
    }

    /* Post back from the create thread side (the main thread here; pre-frame enqueueing
     * happens during create's internal replay): if wake is not initialized before the read
     * callback, the post-back/replay path crashes outright (H1 tripwire). */
    if (post(rt, "{\"n\":4242}", 10) != 0) return 1;
    json = NULL;
    if (take(rt, &json, &len, 5000) != 0 || !strstr(json, "\"ack\":4242")) {
        fprintf(stderr, "[replay] 6b post-back post_message got no JS echo (got=%s)\n",
                json ? json : "<none>");
        if (json) qz_free_message(json);
        return 1;
    }
    qz_free_message(json);   /* 6c: pre first, ack after - FIFO order witnessed by the order taken */

    qz_wait_idle(rt);
    qz_free(rt);
    printf("[replay] ok 6: pre-ready frames on first drain + post-back echo arrived + FIFO order (H1 tripwire passed)\n");
    return 0;
}

/* 7 stress thread: posts N messages to rt (main thread consumes per the three-step protocol) */
#define FD_STRESS 200
static void *stress_poster(void *arg) {
    qz_t *rt = (qz_t *)arg;
    for (int i = 0; i < FD_STRESS; i++) {
        char m[64];
        /* ids start at 1000: avoid the n=7 echo warmed up by 7a, so sequence numbers never alias */
        int n = sprintf(m, "{\"n\":%d}", 1000 + i);
        if (post(rt, m, (size_t)n) != 0) return (void *)1;
    }
    return NULL;
}

/* Drain the eventfd counter to EAGAIN (step 2 of the three-step protocol). */
static void fd_clear(int fd) {
    uint64_t v;
    while (read(fd, &v, sizeof v) == (ssize_t)sizeof v) {}
}

/* -- 7 fd: readable hint + three-step protocol termination + lost-wakeup immunity -- */
static int mode_fd(void) {
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = kScriptEcho;
    qz_t *rt = qz_create(&cfg);
    if (!rt) { fprintf(stderr, "[fd] qz_create failed\n"); return 1; }
    int fd = qz_message_fd(rt);
    if (fd < 0) { fprintf(stderr, "[fd] qz_message_fd returned %d (should be an eventfd on Linux)\n", fd); return 1; }

    /* 7a readable hint: poll times out when the box is empty; after posting and taking one, poll is silent; post again and it is immediately readable */
    struct pollfd pfd = { .fd = fd, .events = POLLIN };
    char *json = NULL; size_t len = 0;
    fd_clear(fd);
    if (poll(&pfd, 1, 100) != 0) {
        fprintf(stderr, "[fd] 7a poll should not be readable while box is empty\n"); return 1;
    }
    if (post(rt, "{\"n\":7}", 7) != 0) return 1;
    if (poll(&pfd, 1, 2000) <= 0) {
        fprintf(stderr, "[fd] 7a poll did not become readable after enqueue\n"); return 1;
    }
    if (take(rt, &json, &len, 2000) != 0) {
        fprintf(stderr, "[fd] 7a poll readable but recv got nothing\n"); return 1;
    }
    qz_free_message(json);
    printf("[fd] ok 7a: qz_message_fd readable hint flips with enqueue + pairs with recv\n");

    /* 7b three-step protocol termination: 1 drain -> 2 clear fd -> 3 recheck empty -> only then block */
    fd_clear(fd);
    while (take(rt, &json, &len, 0) == 0) qz_free_message(json);
    fd_clear(fd);
    if (take(rt, &json, &len, 0) != 0) { /* recheck: empty */ }
    else { qz_free_message(json); fprintf(stderr, "[fd] 7b recheck step missed a message\n"); return 1; }

    /* 7c lost-wakeup immunity stress: poster thread sends 200 while the main thread
     * consumes strictly per protocol. publish-before-signal + the recheck step guarantee that
     * if the box is non-empty when poll times out, the next round's step 1 takes it - all 200
     * received proves nothing is lost. */
    pthread_t th;
    void *poster_err = NULL;
    if (pthread_create(&th, NULL, stress_poster, rt) != 0) {
        fprintf(stderr, "[fd] 7c pthread_create failed\n");
        return 1;
    }
    long got = 0, bad = 0, expected = 1000;
    uint64_t deadline = now_ms() + 10000;
    while (got < FD_STRESS && now_ms() < deadline) {
        /* 1 drain */
        int drained = 1;
        while (drained) {
            drained = 0;
            while (account_take(rt, "\"seq\":", &expected, &got, &bad, 0) == 0)
                drained = 1;
            if (got >= FD_STRESS) break;
            /* 2 clear fd */
            fd_clear(fd);
            /* 3 recheck: messages arriving between 1 and 2 (chain before counter) must be
             *    seen and handled here - this step is the source of lost-wakeup immunity */
            if (account_take(rt, "\"seq\":", &expected, &got, &bad, 0) == 0)
                continue;
            break;   /* recheck empty: safe to block */
        }
        if (got >= FD_STRESS || now_ms() >= deadline) break;
        /* 4 bounded-timeout poll: protocol termination (never hangs forever) */
        pfd.revents = 0;
        int pr = poll(&pfd, 1, 200);
        if (pr < 0 && errno != EINTR) {
            fprintf(stderr, "[fd] poll error errno=%d\n", errno); return 1;
        }
    }
    pthread_join(th, &poster_err);
    if (poster_err) {
        fprintf(stderr, "[fd] 7c poster thread failed to post - the received-count assertion would mislead, naming it here\n");
        return 1;
    }
    /* tail drain: on poll timeout there may still be chained-but-untaken messages */
    while (account_take(rt, "\"seq\":", &expected, &got, &bad, 0) == 0) {}
    if (got != FD_STRESS || bad) {
        fprintf(stderr, "[fd] 7c stress lost/garbled frames: got=%ld bad=%ld\n", got, bad);
        return 1;
    }
    printf("[fd] ok 7b+7c: three-step protocol terminates and all 200 frames under concurrent stress received, zero lost wakeups\n");

    qz_wait_idle(rt);
    qz_free(rt);
    return 0;
}

/* -- 8 dual: two instances with independent mailboxes/fds -- */
static int mode_dual(void) {
    qz_config_t cfg;
    qz_config_init(&cfg);
    cfg.initial_script = kScriptJobEcho;
    qz_t *rt1 = qz_create(&cfg);
    qz_t *rt2 = qz_create(&cfg);
    if (!rt1 || !rt2) {
        fprintf(stderr, "[dual] qz_create failed (rt1=%p rt2=%p)\n",
                (void *)rt1, (void *)rt2);
        return 1;
    }
    int fd1 = qz_message_fd(rt1), fd2 = qz_message_fd(rt2);
    if (fd1 < 0 || fd2 < 0 || fd1 == fd2) {
        fprintf(stderr, "[dual] 8a two-instance fds not independent (fd1=%d fd2=%d)\n", fd1, fd2);
        return 1;
    }
    printf("[dual] ok 8a: two-instance mailbox fds independent (%d vs %d)\n", fd1, fd2);

    /* Alternating posts: rt1 stream ids 0..299, rt2 stream 1000..1299; every 50 messages a
     * pong bypass frame, with 16KB pad on the rt1 side to force spill (pong carries no id, so
     * FIFO expectations are undisturbed) */
    static char big[16 * 1024 + 64];
    for (int i = 0; i < 300; i++) {
        char m[64];
        int n = sprintf(m, "{\"id\":%d}", i);
        if (post(rt1, m, (size_t)n) != 0) return 1;
        n = sprintf(m, "{\"id\":%d}", 1000 + i);
        if (post(rt2, m, (size_t)n) != 0) return 1;
        if (i % 50 == 49) {
            char *p = big;
            p += sprintf(p, "{\"pong\":%d,\"pad\":\"", i);
            memset(p, 'y', 16 * 1024); p += 16 * 1024;
            *p++ = '"'; *p++ = '}'; *p = '\0';
            if (post(rt1, big, strlen(big)) != 0) return 1;
            n = sprintf(m, "{\"pong\":%d}", 2000 + i);
            if (post(rt2, m, (size_t)n) != 0) return 1;
        }
    }

    /* Main thread consumes both boxes in rotation (timeout slices, never hangs on either
     * box). The loop condition must cover pong bypass frames: a pong (no id) is posted after
     * every 50 id frames, and the last batch of pongs may arrive after the id frames, so
     * pongs must still be drained after got reaches target. */
    long exp1 = 0, exp2 = 1000, got1 = 0, got2 = 0, pongs = 0, bad1 = 0, bad2 = 0;
    uint64_t deadline = now_ms() + 20000;
    while ((got1 < 300 || got2 < 300 || pongs < 12) && now_ms() < deadline) {
        char *json = NULL; size_t len = 0;
        if (take(rt1, &json, &len, 5) == 0) {
            if (strstr(json, "\"pong\":")) pongs++;
            else {
                long v = parse_field(json, "\"id\":");
                if (v < 0 || v != exp1++) bad1++;   /* v<0 = unexpected frame, still counted bad */
                got1++;
            }
            qz_free_message(json);
            continue;
        }
        json = NULL;
        if (take(rt2, &json, &len, 5) == 0) {
            if (strstr(json, "\"pong\":")) pongs++;
            else {
                long v = parse_field(json, "\"id\":");
                if (v < 0 || v != exp2++) bad2++;
                got2++;
            }
            qz_free_message(json);
        }
    }
    if (got1 < 300 || got2 < 300 || bad1 || bad2) {
        fprintf(stderr, "[dual] 8b interleaved flood incomplete/out of order: got1=%ld got2=%ld bad1=%ld bad2=%ld\n",
                got1, got2, bad1, bad2);
        return 1;
    }
    if (pongs != 12) {
        fprintf(stderr, "[dual] 8b pong count=%ld (expected 12)\n", pongs);
        return 1;
    }
    printf("[dual] ok 8b: interleaved flood of 600 frames across two instances, each FIFO lossless, zero cross-box crosstalk\n");

    if (qz_ping(rt1, 2000) != 0 || qz_ping(rt2, 2000) != 0) {
        fprintf(stderr, "[dual] 8c two-instance ping failed\n");
        return 1;
    }
    printf("[dual] ok 8c: qz_ping returned 0 on both instances (each library thread responds independently)\n");

    /* 8c recheck box clean: flood drained; a ping receipt in the box would prove it was not intercepted at the C layer */
    {
        char *j = NULL; size_t l = 0;
        if (take(rt1, &j, &l, 0) == 0) {
            fprintf(stderr, "[dual] 8c rt1 mailbox not empty after ping (receipt leak): %s\n", j);
            qz_free_message(j);
            return 1;
        }
        if (take(rt2, &j, &l, 0) == 0) {
            fprintf(stderr, "[dual] 8c rt2 mailbox not empty after ping (receipt leak): %s\n", j);
            qz_free_message(j);
            return 1;
        }
    }
    printf("[dual] ok 8c': both mailboxes clean after two-instance ping (no receipt leaked into box)\n");

    qz_wait_idle(rt1);
    qz_free(rt1);
    qz_wait_idle(rt2);
    qz_free(rt2);
    printf("[dual] ok 8d: both instances wait_idle+free one after the other, no interference\n");
    return 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
#ifdef QZ_RT_SERVER_PATH
    setenv("QZ_RT_SERVER", QZ_RT_SERVER_PATH, 0);
#endif
    const char *mode = argc > 1 ? argv[1] : "basic";
    int rc;
    if (strcmp(mode, "basic") == 0)       rc = mode_basic();
    else if (strcmp(mode, "crash") == 0)  rc = mode_crash();
    else if (strcmp(mode, "hung") == 0)   rc = mode_hung();
    else if (strcmp(mode, "replay") == 0) rc = mode_replay();
    else if (strcmp(mode, "fd") == 0)     rc = mode_fd();
    else if (strcmp(mode, "dual") == 0)   rc = mode_dual();
    else {
        fprintf(stderr, "usage: %s <basic|crash|hung|replay|fd|dual>\n", argv[0]);
        return 2;
    }

    /* Child-process residue self-check - scoped to this process's own subtree. This check
     * used to live in a shell script counting `pgrep -x qzjs-rt | wc -l`, i.e. every qzjs-rt
     * on the whole machine: another job on a shared runner starting one gave a false
     * AFTER > BEFORE red; conversely, with pgrep missing both sides were 0 and the check
     * silently became a tautology. The only correct scope is "my own children", and only
     * this process has that information (the harness already uses pgrep -P <own pid>).
     * 77 = skip (untestable in this environment), not counted as residue. */
    if (rc != 77) {
        char cmd[128];
        snprintf(cmd, sizeof cmd, "pgrep -P %d -x qzjs-rt", (int)getpid());
        FILE *fp = popen(cmd, "r");
        int leftover = 0;
        if (fp) {
            int p2;
            if (fscanf(fp, "%d", &p2) == 1) leftover = 1;
            pclose(fp);
        }
        if (leftover) {
            fprintf(stderr, "[%s] unreaped qzjs-rt child process residue (within this process subtree)\n",
                    mode);
            if (rc == 0) rc = 1;   /* do not let it pass even with all assertions green: a real leak is worse than an assertion */
        }
    }
    return rc;
}
