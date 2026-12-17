/*
 * qzjs — messages: host ↔ JS JSON message round trip
 *
 * Demonstrates qzjs's core architecture: the host and the runtime communicate
 * only through JSON messages.
 *  - host → JS: qz_post_message(rt, json, len) (thread-safe, callable from any thread)
 *  - JS → host: postMessage lands in the per-rt mailbox, consumed by the host
 *    with qz_recv_message (the library calls no host callback; the consuming
 *    thread is entirely up to the host)
 *
 * This example runs a "request-response" state machine: the host sends three
 * commands, echo / add / date, the JS onmessage handler replies to each, and
 * the host prints them one by one.
 *
 * Build:
 *   cd build
 *   cmake -DQZ_BUILD_EXAMPLES=ON ..
 *   cmake --build . --target qz_messages
 * Run:
 *   ./examples/messages/qz_messages
 */
#include <qzjs/qzjs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Drain messages arriving within the timeout_ms window (recv wakes via poll
 * internally, without burning CPU). If the host has its own event system, it
 * can instead take the readable fd from qz_message_fd(rt) and plug it in,
 * consuming per the three-step protocol in the header comments — this example
 * demonstrates the simplest timed recv. */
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
        printf("[host]  received: %.*s\n", (int)len, json);
        qz_free_message(json);
        timeout_ms = 0;             /* first one arrived → just drain the rest */
    }
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);   /* line buffering: messages visible immediately */
#ifdef QZ_RT_SERVER_PATH
    setenv("QZ_RT_SERVER", QZ_RT_SERVER_PATH, 0);
#endif
    qz_config_t cfg;
    qz_config_init(&cfg);

    /* JS side: an onmessage command dispatcher, dispatching on the cmd field */
    cfg.initial_script =
        "globalThis.onmessage = function (e) {\n"
        "  var d = e.data;\n"
        "  if (d.cmd === 'echo') {\n"
        "    postMessage({ ok: true, echo: d.text });\n"
        "  } else if (d.cmd === 'add') {\n"
        "    postMessage({ ok: true, sum: d.a + d.b });\n"
        "  } else if (d.cmd === 'date') {\n"
        "    postMessage({ ok: true, date: new Date().toISOString() });\n"
        "  } else {\n"
        "    postMessage({ ok: false, error: 'unknown cmd: ' + d.cmd });\n"
        "  }\n"
        "};\n"
        "postMessage({ ready: true });\n";

    qz_t *rt = qz_create(&cfg);
    if (!rt) {
        fprintf(stderr, "Failed to create qzjs runtime\n");
        return 1;
    }

    /* Wait for JS's ready message to land in the mailbox */
    host_drain(rt, 1000);

    const char *reqs[] = {
        "{\"cmd\":\"echo\",\"text\":\"hello from host\"}",
        "{\"cmd\":\"add\",\"a\":20,\"b\":22}",
        "{\"cmd\":\"date\"}",
        "{\"cmd\":\"bogus\"}",
    };
    for (size_t i = 0; i < sizeof(reqs) / sizeof(reqs[0]); i++) {
        printf("[host]  send:  %s\n", reqs[i]);
        if (qz_post_message(rt, reqs[i], strlen(reqs[i])) != 0) {
            fprintf(stderr, "[host] qz_post_message failed (OOM or invalid length)\n");
            qz_destroy(rt);
            return 1;
        }
        host_drain(rt, 1000);        /* wait for JS to process + reply to land */
    }

    qz_destroy(rt);
    printf("[host]  runtime destroyed\n");
    return 0;
}
