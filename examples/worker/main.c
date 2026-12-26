/*
 * qzjs — worker: real-thread Web Worker example
 *
 * The parent runtime creates a worker on a separate thread with
 * new Worker('file://.../worker.js'), communicating both ways via
 * postMessage (structured cloning). The worker's echo goes through the parent
 * JS onmessage into the host's postMessage, and the host consumes it from the
 * mailbox.
 *
 * M-P7 host contract: the library calls no host callback — outbound messages
 * always go into the per-rt mailbox, which the host consumes with
 * qz_recv_message (woken via poll internally).
 *
 * Build:
 *   cd build
 *   cmake -DQZ_BUILD_EXAMPLES=ON ..
 *   cmake --build . --target qz_worker
 * Run:
 *   ./examples/worker/qz_worker
 *   (the worker script path in the program is a file:// absolute path injected at build time)
 */
#include <qzjs/qzjs.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef QZ_WORKER_SCRIPT
#error "QZ_WORKER_SCRIPT must be defined by CMake (file:// absolute path)"
#endif

/* Consume all messages arriving within the window */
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
        printf("[host] received: %.*s\n", (int)len, json);
        qz_free_message(json);
        timeout_ms = 0;
    }
}

int main(void) {
#ifdef QZ_RT_SERVER_PATH
    setenv("QZ_RT_SERVER", QZ_RT_SERVER_PATH, 0);
#endif
    qz_config_t cfg;
    qz_config_init(&cfg);
    /* Parent script: create the worker, send a message, receive the echo */
    cfg.initial_script =
        "var w = new Worker('" QZ_WORKER_SCRIPT "');\n"
        "w.onmessage = function (e) {\n"
        "  console.log('parent thread received worker echo: ' + e.data);\n"
        "  postMessage({ from: 'parent', got: e.data });\n"
        "};\n"
        "w.postMessage('ping from parent');\n"
        "console.log('worker created');\n";

    qz_t *rt = qz_create(&cfg);
    if (!rt) {
        fprintf(stderr, "Failed to create qzjs runtime\n");
        return 1;
    }

    host_drain(rt, 2000);            /* wait for the worker round trip to land */
    qz_destroy(rt);
    printf("[host] done.\n");
    return 0;
}
