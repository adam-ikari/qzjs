/*
 * qzjs — hello: minimal example
 *
 * Flow: create runtime → execute JS (console.log + postMessage) → host receives
 * message → host sends message to JS → destroy.
 *
 * M-P7 host contract (mailbox model): the library calls no host function. JS's
 * postMessage lands in the per-rt mailbox, and the host consumes it with
 * qz_recv_message at a time/thread of its choosing (woken via poll internally,
 * without burning CPU).
 *
 * Build:
 *   cd build
 *   cmake -DQZ_BUILD_EXAMPLES=ON ..
 *   cmake --build . --target qz_hello
 * Run:
 *   ./examples/hello/qz_hello
 */
#include <qzjs/qzjs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Consume all messages arriving within the window: wait at most timeout_ms for
 * each; on timeout (returns 1) stop. */
static void host_drain(qz_t *rt, int timeout_ms) {
    for (;;) {
        char *json = NULL;
        size_t len = 0;
        int r = qz_recv_message(rt, &json, &len, timeout_ms);
        /* The three states must be told apart: 0 = received; 1 = no message in
         * the window (normal finish); -1 = argument/state error. Breaking on
         * both -1 and 1 treats an error as "no more messages", and the host
         * silently processes fewer messages while believing all is well. */
        if (r < 0) {
            fprintf(stderr, "[host] qz_recv_message failed (argument or state error)\n");
            break;
        }
        if (r == 1) break;           /* no message in the window */
        printf("[host] received JS message: %.*s\n", (int)len, json);
        qz_free_message(json);
        timeout_ms = 0;             /* first one arrived → just drain the rest */
    }
}

int main(void) {
#ifdef QZ_RT_SERVER_PATH
    setenv("QZ_RT_SERVER", QZ_RT_SERVER_PATH, 0);
#endif
    qz_config_t cfg;
    qz_config_init(&cfg);
    /* JS side: console.log goes to the native console; postMessage goes into the host mailbox */
    cfg.initial_script =
        "console.log('hello from qzjs!');\n"
        "postMessage({ greeting: 'hello from JS', ts: Date.now() });\n"
        "onmessage = function (e) {\n"
        "  console.log('JS received host message: ' + JSON.stringify(e.data));\n"
        "  postMessage({ reply: 'pong' });\n"
        "};\n";

    qz_t *rt = qz_create(&cfg);
    if (!rt) {
        fprintf(stderr, "Failed to create qzjs runtime\n");
        return 1;
    }

    /* Wait for the initial script's postMessage to land in the mailbox */
    host_drain(rt, 1000);

    /* Host → JS */
    const char *ping = "{\"cmd\":\"ping\"}";
    printf("[host] sending message to JS: %s\n", ping);
    /* Report a delivery failure instead of waiting on: host_drain has a window
     * cap, so after a failure you would see "nothing received" and could not
     * tell that the message was never sent. */
    if (qz_post_message(rt, ping, strlen(ping)) != 0) {
        fprintf(stderr, "[host] qz_post_message failed (OOM or invalid length)\n");
        qz_destroy(rt);
        return 1;
    }

    /* Wait for the JS reply */
    host_drain(rt, 1000);

    qz_destroy(rt);
    printf("[host] runtime destroyed\n");
    return 0;
}
