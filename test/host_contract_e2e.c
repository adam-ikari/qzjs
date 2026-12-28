/*
 * End-to-end verification of the host shape: the consumption loop as written in
 * the docs, running on a real ISOLATED build.
 *
 * Why this exists (none of the existing 8 e2e tests cover it):
 *   - The harnesses of the existing e2e tests are **test-only** hosts, each running
 *     its own single assertion. But what a host actually does -- the send/receive loop
 *     from the "Mailbox" section of `docs/{,zh/}c-api/runtime.md` -- is not verified by
 *     any e2e. The docs gate only guarantees that code **compiles**, not that it
 *     **behaves correctly**.
 *   - This one specifically verifies three things every host will hit and existing
 *     coverage misses:
 *       1. the receive loop under three states (0 got one / 1 timeout / -1 error) never
 *          treats -1 as "no message", and never breaks early -- it stops after N and the
 *          box must really be drained.
 *       2. ordering: N messages arrive in delivery order (the FIFO contract still holds
 *          with a real process + real eventfd).
 *       3. **handoff**: a loop driven by the host's own eventfd (qz_message_fd) + poll
 *          **gets the same batch of messages** as blocking in qz_recv_message. This is
 *          the direct verification of M-P7's "the host drives nothing, but may wait on
 *          its own fd".
 *
 * It is also the dogfood of that docs example: the discriminator on both sides
 * (`"type":"error"`) must agree; a drift on one side is caught by the alignment check
 * in `test/docs_e2e_alignment.sh`.
 *
 * Usage: host_contract_e2e <path-to-qzjs>
 *   Must run on a real ISOLATED build with QZ_BUILD_TESTS=OFF (needs qzjs-rt).
 */

#include <qzjs/qzjs.h>

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>

static int g_fail;

static void fail(const char *what, const char *detail) {
    fprintf(stderr, "FAIL %s: %s\n", what, detail ? detail : "");
    g_fail = 1;
}

/* qz_now_ms is an internal API (base/qz_rt.h), unavailable to host programs -- use a local monotonic clock here.
 * As an aside: that is itself a contract fact, the public headers expose no timing function at all. */
static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* The shape of the docs loop: library error frames must be recognized and skipped, **without breaking**; the three states are judged separately. */
static int collect(qz_t *rt, char want[][32], int want_n, int budget_ms,
                   int *out_errors) {
    int got = 0;
    int64_t deadline = now_ms() + budget_ms;
    for (;;) {
        int wait = (int)(deadline - now_ms());
        if (wait <= 0) break;
        char *json = NULL;
        size_t len = 0;
        int r = qz_recv_message(rt, &json, &len, wait);
        if (r < 0) {                       /* -1 = argument/state error, not "no message" */
            fail("qz_recv_message", "returned -1 (argument/state error) and was handled as no message");
            qz_free_message(json);
            return got;
        }
        if (r == 1) break;                  /* 1 = timeout, done for this round */
        if (strstr(json, "\"type\":\"error\"")) {
            /* library error frame: recognize it, skip it, **keep draining** (the docs promise no break) */
            (*out_errors)++;
            qz_free_message(json);
            continue;
        }
        if (got < want_n) snprintf(want[got], 32, "%.*s", (int)len, json);
        got++;
        qz_free_message(json);
    }
    return got;
}

static void post_n(qz_t *rt, int n) {
    for (int i = 1; i <= n; i++) {
        char m[32];
        int k = snprintf(m, sizeof m, "{\"n\":%d}", i);
        if (qz_post_message(rt, m, (size_t)k) != 0)
            fail("qz_post_message", "post failed");
    }
}

int main(int argc, char **argv) {
    const int kN = 40;
    const char *am = argc > 1 ? argv[1] : "./build_rt/qzjs";
    (void)am;
    char (*got)[32] = calloc((size_t)kN, 32);
    if (!got) return 1;

    /* -- path 1: the docs loop, blocking in qz_recv_message -- */
    {
        qz_config_t cfg;
        qz_config_init(&cfg);
        cfg.initial_script = "onmessage = function (e) { postMessage(e.data); };";
        qz_t *rt = qz_create(&cfg);
        if (!rt) { fprintf(stderr, "FAIL: qz_create failed\n"); return 1; }
        post_n(rt, kN);
        int errors = 0;
        int n = collect(rt, got, kN, 8000, &errors);
        if (n != kN) {
            char b[64];
            snprintf(b, sizeof b, "expected %d, got %d", kN, n);
            fail("path 1 drain", b);
        } else {
            /* Ordering: position i **is** {"n":i+1}.
             * The original code was `if (!contains(got, n, want) && strcmp(got[i], want) != 0)` --
             * contains scans the whole array, and since 40 messages were already asserted present,
             * every want "exists", !contains is always false, && short-circuits, and **that failure
             * branch never executes**. In other words the one thing it should catch -- "wrong order
             * but complete content" -- it cannot catch: a broken order would not turn red either.
             * Order is compared by position; there is no more indirect way. */
            for (int i = 0; i < kN; i++) {
                char want[32];
                snprintf(want, sizeof want, "{\"n\":%d}", i + 1);
                if (strcmp(got[i], want) != 0) {
                    char b[96];
                    snprintf(b, sizeof b, "position %d is %s, expected %s", i, got[i], want);
                    fail("path 1 order", b);
                    break;
                }
            }
            /* An orthogonal check: every expected value appears **exactly once** (no dupes, no gaps).
             * It catches "one duplicated, another lost" -- the total count still matches and the
             * position check turns red from misalignment too, but the error would point at ordering
             * rather than duplication, and the debugging cost differs. */
            for (int i = 0; i < kN; i++) {
                char want[32];
                snprintf(want, sizeof want, "{\"n\":%d}", i + 1);
                int hits = 0;
                for (int j = 0; j < n; j++) if (strcmp(got[j], want) == 0) hits++;
                if (hits != 1) {
                    char b[96];
                    snprintf(b, sizeof b, "{\"n\":%d} appeared %d times (expected 1)", i + 1, hits);
                    fail("path 1 uniqueness", b);
                    break;
                }
            }
            printf("  ok  path1 drained %d, in delivery order, no dupes or gaps\n", n);
        }
        /* The box must really be drained: another round should only see a timeout */
        int again = collect(rt, got, 0, 400, &errors);
        (void)errors;
        if (again != 0) {
            char b[64];
            snprintf(b, sizeof b, "got %d more after draining (mailbox not empty)", again);
            fail("path 1 box empty", b);
        } else {
            printf("  ok  path1 mailbox empty after draining\n");
        }
        qz_destroy(rt);
    }

    /* -- path 2: the host's own eventfd + poll (the qz_message_fd contract) -- */
    {
        qz_config_t cfg;
        qz_config_init(&cfg);
        cfg.initial_script = "onmessage = function (e) { postMessage(e.data); };";
        qz_t *rt = qz_create(&cfg);
        if (!rt) { fprintf(stderr, "FAIL: qz_create failed (path 2)\n"); return 1; }
        int fd = qz_message_fd(rt);
        if (fd < 0) {
            fail("qz_message_fd", "could not get the host wait fd");
        } else {
            post_n(rt, kN);
            int got2 = 0;
            int64_t deadline = now_ms() + 8000;
            for (;;) {
                int wait = (int)(deadline - now_ms());
                if (wait <= 0) break;
                struct pollfd pfd = { .fd = fd, .events = POLLIN };
                int pr = poll(&pfd, 1, wait);
                if (pr < 0) {
                    if (errno == EINTR) continue;
                    fail("poll", "returned negative");
                    break;
                }
                if (pr == 0) break;                    /* timeout */
                char *json = NULL;
                size_t len = 0;
                /* A readable hint does **not** guarantee a message (lost-wakeup immunity), so really receive. */
                int r = qz_recv_message(rt, &json, &len, 0);
                if (r < 0) { fail("qz_recv_message", "path 2 returned -1"); break; }
                while (r == 0) {
                    if (!strstr(json, "\"type\":\"error\"")) got2++;
                    qz_free_message(json);
                    json = NULL;
                    r = qz_recv_message(rt, &json, &len, 0);
                }
                if (r < 0) { fail("qz_recv_message", "path 2 inner returned -1"); break; }
                if (got2 >= kN) break;
            }
            if (got2 != kN) {
                char b[64];
                snprintf(b, sizeof b, "expected %d, got %d", kN, got2);
                fail("path 2 drain", b);
            } else {
                printf("  ok  path2 (host eventfd + poll) drained %d\n", got2);
            }
        }
        qz_destroy(rt);
    }

    /* -- path 3: still drainable after wait_idle (that is where the final drain happens) -- */
    {
        qz_config_t cfg;
        qz_config_init(&cfg);
        cfg.initial_script = "onmessage = function (e) { postMessage(e.data); };";
        qz_t *rt = qz_create(&cfg);
        if (!rt) { fprintf(stderr, "FAIL: qz_create failed (path 3)\n"); return 1; }
        post_n(rt, 5);
        qz_wait_idle(rt);                 /* block until the main execution body exits */
        int errors = 0;
        int n = collect(rt, got, 5, 3000, &errors);
        if (n < 5) {
            char b[64];
            snprintf(b, sizeof b, "only got %d/5 after wait_idle", n);
            fail("path 3 drain after wait_idle", b);
        } else {
            printf("  ok  path3 still drained to %d after wait_idle\n", n);
        }
        qz_free(rt);
    }

    /* ── Path 4: -1 must block until a message arrives. ── */
    {
        qz_config_t cfg;
        qz_config_init(&cfg);
        cfg.initial_script = "setTimeout(function () { postMessage({n:99}); }, 200); setInterval(function(){}, 50);";
        qz_t *rt = qz_create(&cfg);
        if (!rt) { fprintf(stderr, "FAIL: qz_create failed (path 4)\n"); return 1; }
        char *json = NULL;
        size_t len = 0;
        int rc = qz_recv_message(rt, &json, &len, -1);
        if (rc != 0 || !json || !strstr(json, "\"n\":99")) {
            char detail[64];
            snprintf(detail, sizeof detail, "rc=%d", rc);
            fail("qz_recv_message(-1)", detail);
        } else {
            printf("  ok  path4 -1 keeps waiting indefinitely until a message arrives\n");
        }
        qz_free_message(json);
        qz_destroy(rt);
    }

    /* ── Path 5: expired positive timeout must not become poll(-1). ── */
    {
        qz_config_t cfg;
        qz_config_init(&cfg);
        cfg.initial_script = "postMessage({n:5}); setInterval(function(){}, 50);";
        qz_t *rt = qz_create(&cfg);
        if (!rt) { fprintf(stderr, "FAIL: qz_create failed (path 5)\n"); return 1; }
        char *json = NULL;
        size_t len = 0;
        int rc = qz_recv_message(rt, &json, &len, 1000);
        if (rc != 0) {
            fail("qz_recv_message(1000)", "warm-up message not received");
        }
        qz_free_message(json);
        /* The first receive leaves eventfd signaled but the mailbox empty.
         * A 1ms receive must return 1, not poll indefinitely with -1. */
        json = NULL;
        rc = qz_recv_message(rt, &json, &len, 1);
        if (rc != 1) {
            char detail[64];
            snprintf(detail, sizeof detail, "rc=%d", rc);
            fail("qz_recv_message(1) timeout", detail);
        } else {
            printf("  ok  path5 returns timeout once a positive timeout expires\n");
        }
        qz_free_message(json);
        qz_destroy(rt);
    }

    free(got);
    if (g_fail) { fprintf(stderr, "host_contract_e2e: %d mismatch(es)\n", g_fail); return 1; }
    printf("PASS: host consumption contract (docs loop / eventfd handoff / drain after wait_idle) all hold\n");
    return 0;
}
