// test_worker_gtest.cpp -- Task 4: real-thread Web Worker
#include "test_host.h"

// Worker echo round trip: parent -> worker 'hello' -> worker echoes -> parent onmessage -> host.
// The event order is deterministic: the eval ack arrives first (the parent thread posts it when
// dispatching the eval command), the worker echo follows (the worker thread handles it
// asynchronously + the parent thread dispatches on its next wake), and both are written into the
// host inbox in order by the parent thread.
TEST(worker_, message_roundtrip) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_echo.js');\n"
        "w.onmessage = function(e){ postMessage({v: e.data}); };\n"
        "w.postMessage('hello');\n"
        "'started'", &out));

    ASSERT_TRUE(host_wait_msg(h, &out));   /* wait for the worker echo */
    EXPECT_NE(std::string::npos, out.find("hello")) << "got: " << out;
    host_destroy(h);
}

// A tight JS loop never returns to the worker's uv loop; terminate() sets the
// runtime interrupt flag so the engine aborts it and the join in teardown
// returns (without it, this test hangs forever).
TEST(worker_, terminate_busy_loop) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_busy.js');\n"
        "w.onmessage = function(e){ postMessage(e.data); };\n"
        "'started'", &out));
    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("looping")) << "got: " << out;
    ASSERT_TRUE(host_eval(h, "w.terminate(); 'ok'", &out));
    EXPECT_NE(std::string::npos, out.find("ok")) << "got: " << out;
    host_destroy(h);
}

// terminate: after the worker exits, the parent runtime can still eval normally (the worker
// thread is joined during parent teardown).
TEST(worker_, terminate) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_idle.js');"
        "w.terminate(); 'ok'", &out));
    EXPECT_NE(std::string::npos, out.find("ok")) << "got: " << out;

    ASSERT_TRUE(host_value(h, "2 + 3", &out));
    EXPECT_NE(std::string::npos, out.find("5")) << "got: " << out;
    host_destroy(h);
}

// Regression: after terminate, the slot must be reclaimed once the worker thread has really
// finished. Slot id = slot index + 1; without reclaiming, repeated host spawn/terminate would
// accumulate to QZ_MAX_WORKERS(16) and the 17th spawn would throw "spawnWorker failed (err -8)"
// (BUSY). All 20 rounds run in one eval: the parent loop gets no dispatch chance between rounds,
// so slots can only be reclaimed and reused on the next spawn.
TEST(worker_, terminate_recycles_slot) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var n = 0;\n"
        "for (var i = 0; i < 20; i++) {\n"
        "  var w = new Worker('file://" TEST_DIR "/worker_idle.js');\n"
        "  w.terminate();\n"
        "  n++;\n"
        "}\n"
        "n", &out, 30000));
    /* The 17th spawn fails -> new Worker throws -> the reply is {"ok":false,...} (no v) */
    EXPECT_NE(std::string::npos, out.find("\"v\":\"20\""))
        << "not all 20 spawn/terminate rounds succeeded (slot not reclaimed): " << out;
    host_destroy(h);
}

// Task 1: a top-level script exception -> the parent's w.onerror receives {type:'error', error:<msg>}
// (the event data), and the worker stays alive (a parent->worker round trip still works afterwards).
TEST(worker_, error_notifies_parent) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_throw.js');\n"
        "w.onmessage = function(e){ postMessage({v: e.data}); };\n"
        "w.onerror = function(e){ postMessage({err: e.data}); };\n"
        "'started'", &out));

    ASSERT_TRUE(host_wait_msg(h, &out));   /* w.onerror -> {err: e.data} */
    /* Assert on the "err" key: if routing is broken and the error message lands in w.onmessage,
     * the payload is {v: {...}} (key "v", not "err"), and asserting only "error"/"boom" could not
     * distinguish the two paths. */
    EXPECT_NE(std::string::npos, out.find("\"err\"")) << "got: " << out;
    EXPECT_EQ(std::string::npos, out.find("\"v\"")) << "got: " << out;
    EXPECT_NE(std::string::npos, out.find("boom")) << "got: " << out;

    /* Worker is alive: a parent -> worker round trip still works */
    ASSERT_TRUE(host_eval(h, "w.postMessage('ping'); 'ok'", &out));
    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("ping")) << "got: " << out;
    host_destroy(h);
}

// Task 1: a top-level script exception -> the worker's self.onerror receives an ErrorEvent (whose
// message contains the exception text), and it can report back to the parent via postMessage.
TEST(worker_, error_fires_self_onerror) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_self_error.js');\n"
        "w.onmessage = function(e){ postMessage({v: e.data}); };\n"
        "'started'", &out));

    /* worker's self.onerror -> postMessage({workerErr: e.message}) -> parent onmessage */
    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("workerErr")) << "got: " << out;
    EXPECT_NE(std::string::npos, out.find("boom")) << "got: " << out;
    host_destroy(h);
}

// Task 2: importScripts synchronously loads an additional file:// script (the worker receives the
// path via onmessage, calls importScripts synchronously, then sends back the EXTRA global).
TEST(worker_, import_scripts) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_import.js');\n"
        "w.onmessage = function(e){ postMessage({v: e.data}); };\n"
        "w.postMessage('file://" TEST_DIR "/worker_extra.js');\n"
        "'started'", &out));
    ASSERT_TRUE(host_wait_msg(h, &out));   /* worker sends EXTRA back */
    EXPECT_NE(std::string::npos, out.find("42")) << "got: " << out;
    host_destroy(h);
}

// transferable: parent -> worker passes an ArrayBuffer + transfer list, the worker echoes the
// content, and the parent's original buffer is detached (byteLength -> 0).
TEST(worker_, transfer_arraybuffer_parent_to_worker) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var ab = new ArrayBuffer(4);\n"
        "new Uint8Array(ab).set([10, 20, 30, 40]);\n"
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_echo.js');\n"
        "w.onmessage = function(e){ postMessage({v: Array.prototype.join.call(new Uint8Array(e.data), ','), src: ab.byteLength}); };\n"
        "w.postMessage(ab, [ab]);\n"
        "'started'", &out));

    ASSERT_TRUE(host_wait_msg(h, &out));   /* worker echoes the content */
    EXPECT_NE(std::string::npos, out.find("\"v\":\"10,20,30,40\"")) << "got: " << out;
    EXPECT_NE(std::string::npos, out.find("\"src\":0")) << "got: " << out;   /* parent's original buffer detached */
    host_destroy(h);
}

// transferable: worker -> parent passes an ArrayBuffer + transfer list, the parent receives the
// content, and the worker's original buffer is detached (byteLength -> 0).
TEST(worker_, transfer_arraybuffer_worker_to_parent) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_transfer.js');\n"
        "w.onmessage = function(e){ var d = e.data; if (d.buf !== undefined) { postMessage({bufc: Array.prototype.join.call(new Uint8Array(d.buf), ',')}); } else { postMessage({after: d.after, c: d.contents}); } };\n"
        "w.postMessage('go');\n"
        "'started'", &out));

    /* First message: the parent receives the transferred ArrayBuffer, content intact */
    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("\"bufc\":\"7,8,9,10\"")) << "got: " << out;
    /* Second message: the worker side is detached (byteLength === 0) and the content matches */
    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("\"after\":0")) << "got: " << out;
    EXPECT_NE(std::string::npos, out.find("\"c\":\"7,8,9,10\"")) << "got: " << out;
    host_destroy(h);
}

// transferable: parent -> worker transfers a MessagePort (w.postMessage(..., [port1])); the worker's
// event.ports[0] receives the port and sends 'ready' back through it; the parent's port2.onmessage
// receives it. Afterwards parent port2 <-> worker port1 echoes both ways.
TEST(worker_, transfer_messageport) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var ch = new MessageChannel();\n"
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_port.js');\n"
        "ch.port2.onmessage = function(e){ postMessage({port: e.data}); };\n"
        "w.postMessage('init', [ch.port1]);\n"
        "'started'", &out));

    /* The worker sends 'ready' back through the transferred port -> parent port2.onmessage -> host */
    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("\"port\":\"ready\"")) << "got: " << out;
    host_destroy(h);
}

// transferable: bidirectional communication after the transfer -- parent port2 -> worker port1
// (worker_port.js echoes 'echo:<msg>'); meanwhile the parent's original port1 is detached.
TEST(worker_, transfer_messageport_bidirectional) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var ch = new MessageChannel();\n"
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_port.js');\n"
        "ch.port2.onmessage = function(e){ postMessage({port: e.data}); };\n"
        "w.postMessage('init', [ch.port1]);\n"
        "globalThis.p2 = ch.port2;\n"
        "globalThis.p1 = ch.port1;\n"
        "'started'", &out));

    /* First message: the worker sends 'ready' after receiving the port -> parent port2.onmessage -> host */
    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("\"port\":\"ready\"")) << "got: " << out;

    /* Parent port2.postMessage('ping') -> worker port echoes 'echo:ping' -> parent */
    ASSERT_TRUE(host_eval(h, "p2.postMessage('ping'); 'sent'", &out));
    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("\"port\":\"echo:ping\"")) << "got: " << out;

    /* The parent's original port1 is detached (it was transferred) */
    ASSERT_TRUE(host_value(h, "p1._detached ? 'detached' : 'active'", &out));
    EXPECT_NE(std::string::npos, out.find("detached")) << "got: " << out;
    host_destroy(h);
}

// transferable: worker -> parent transfers a MessagePort. The worker creates a channel and
// postMessage(data, [port1]) transfers port1 to the parent; the parent's event.ports[0] receives
// a port proxy, sends 'ping' through it -> the worker's peer port2 echoes 'echo:ping' back;
// the worker's original port1 is detached. This direction was unsupported in v1 (the parent had
// no workerId routing info -- the worker side hard-coded peerThread 'parent', so the parent's
// proxy port could not route back to the worker); this case verifies bidirectional communication
// after the fix (pal.workerId on the worker side).
TEST(worker_, transfer_messageport_worker_to_parent) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_to_parent.js');\n"
        "w.onmessage = function(e){ if (e.ports && e.ports[0]) globalThis.p = e.ports[0]; postMessage({got: e.data}); };\n"
        "w.postMessage('init');\n"
        "'started'", &out));

    /* First message: the worker transfers the port to the parent -> event.ports[0] is usable, payload {ready:true} */
    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("\"got\"")) << "got: " << out;
    EXPECT_NE(std::string::npos, out.find("ready")) << "got: " << out;

    /* Second message: the worker's original port1 is detached (transfer semantics) */
    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("detached")) << "got: " << out;

    /* Parent sends 'ping' through the transferred port p -> worker port2 echoes 'echo:ping' -> p.onmessage */
    ASSERT_TRUE(host_eval(h,
        "globalThis.p.onmessage = function(e){ postMessage({back: e.data}); };\n"
        "p.postMessage('ping'); 'sent'", &out));
    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("\"back\":\"echo:ping\"")) << "got: " << out;
    host_destroy(h);
}

// transferable: several workers concurrently each create a channel and transfer it to the parent.
// Each transferred port becomes an independent proxy on the parent side, and routing must go back to
// the "correct" worker (workerIds not mixed up): p1's reply must come from w1, p2's from w2; and
// p1/p2's _peerThread must equal w1/w2's workerId (1/2) respectively. This verifies worker->parent
// transfer workerId routing under concurrency.
TEST(worker_, transfer_messageport_multi_worker) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "globalThis.w1 = new Worker('file://" TEST_DIR "/worker_to_parent.js');\n"
        "globalThis.w2 = new Worker('file://" TEST_DIR "/worker_to_parent.js');\n"
        "w1.onmessage = function(e){ if (e.ports && e.ports[0]) globalThis.p1 = e.ports[0]; };\n"
        "w2.onmessage = function(e){ if (e.ports && e.ports[0]) globalThis.p2 = e.ports[0]; };\n"
        "w1.postMessage('init'); w2.postMessage('init');\n"
        "'started'", &out));

    /* Poll until both proxy ports are in place (each worker transferred successfully) */
    ASSERT_TRUE(host_poll_until_value(h,
        "(globalThis.p1 && globalThis.p2) ? 'both-ports-ready' : 'waiting'",
        "both-ports-ready", &out));

    /* Assert p1/p2 route to their own workerId (w1=1, w2=2), not mixed up */
    ASSERT_TRUE(host_value(h, "p1._peerThread + ':' + p2._peerThread", &out));
    EXPECT_EQ(std::string("1:2"), out) << "got: " << out;

    /* p1/p2 send concurrently; replies carry a source label */
    ASSERT_TRUE(host_eval(h,
        "globalThis.p1.onmessage = function(e){ postMessage({from:'p1', data:e.data}); };\n"
        "globalThis.p2.onmessage = function(e){ postMessage({from:'p2', data:e.data}); };\n"
        "p1.postMessage('ping-A'); p2.postMessage('ping-B');\n"
        "'sent'", &out));

    /* Wait for both replies: p1 returns 'echo:ping-A' (from w1), p2 returns 'echo:ping-B' (from w2) */
    bool got1 = false, got2 = false;
    for (int i = 0; i < 2; i++) {
        ASSERT_TRUE(host_wait_msg(h, &out));
        if (out.find("\"from\":\"p1\"") != std::string::npos &&
            out.find("echo:ping-A") != std::string::npos) got1 = true;
        if (out.find("\"from\":\"p2\"") != std::string::npos &&
            out.find("echo:ping-B") != std::string::npos) got2 = true;
    }
    EXPECT_TRUE(got1) << "p1 received no reply from w1 (routing mixed up?) last: " << out;
    EXPECT_TRUE(got2) << "p2 received no reply from w2 (routing mixed up?) last: " << out;
    host_destroy(h);
}

// transferable: after the worker transfers a port to the parent, terminate the worker. Sending
// through the parent's proxy port must not throw or crash -- qz_worker_post checks the worker's
// shutting_down flag and drops silently, so the message is not delivered (graceful failure).
TEST(worker_, transfer_messageport_terminate_worker) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_to_parent.js');\n"
        "w.onmessage = function(e){ if (e.ports && e.ports[0]) globalThis.p = e.ports[0]; };\n"
        "w.postMessage('init');\n"
        "'started'", &out));

    /* Wait until the parent receives the transferred proxy port */
    ASSERT_TRUE(host_poll_until_value(h,
        "globalThis.p ? 'port-ready' : 'waiting'", "port-ready", &out));

    /* terminate worker */
    ASSERT_TRUE(host_value(h, "w.terminate(); 'terminated'", &out));
    EXPECT_NE(std::string::npos, out.find("terminated")) << "got: " << out;

    /* Send through the proxy port: no throw (worker is shutting_down, message dropped silently) */
    ASSERT_TRUE(host_value(h,
        "try { p.postMessage('after-terminate'); 'no-throw'; } catch (e) { 'throw:' + e.message; }",
        &out));
    EXPECT_NE(std::string::npos, out.find("no-throw")) << "got: " << out;
    host_destroy(h);
}

// transferable: multi-hop transfer -- parent->worker transfers port1 (w.postMessage('init',[port1]));
// the worker then posts the same port back to the parent (worker_multihop.js, second hop); the parent's
// event.ports[0] receives the port that came back over multiple hops, and it should re-establish
// same-thread entanglement with its local port2 (_peerThread === 'local'), allowing same-thread echo
// communication. v1 only supports a single cross-thread transfer (parent->worker or worker->parent);
// the multi-hop case (parent->worker->parent) relies on rebuilding the entanglement -- the boot shim's
// transfer ref must keep the original port's peer-thread info (not hardcode pal.workerId()), and the
// receiving side's __qz_port_from_ref__ must rebuild the local entanglement.
TEST(worker_, transfer_messageport_multihop) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var ch = new MessageChannel();\n"
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_multihop.js');\n"
        "globalThis.p2 = ch.port2;\n"
        "globalThis.p2got = null; globalThis.pgot = null;\n"
        "p2.onmessage = function(e){ globalThis.p2got = e.data; };\n"
        "w.onmessage = function(e){ if (e.ports && e.ports[0]) { globalThis.p = e.ports[0]; postMessage({fwd: e.data, p1detached: ch.port1._detached}); } };\n"
        "w.postMessage('init', [ch.port1]);\n"
        "'started'", &out));

    /* First message: the worker transfers the received port back to the parent -> the parent's
       event.ports[0] gets the multi-hop port; the parent's original port1 is detached (first-transfer semantics) */
    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("\"fwd\"")) << "got: " << out;
    EXPECT_NE(std::string::npos, out.find("forwarding")) << "got: " << out;
    EXPECT_NE(std::string::npos, out.find("\"p1detached\":true")) << "got: " << out;

    /* The multi-hop port is same-thread entangled with the parent's port2: delivery of
       p.postMessage('ping') is an async task (microtask), so p2.onmessage no longer runs synchronously;
       poll p2got instead of reading the result synchronously in the eval response (same change as
       MessageChannel in test_polyfill_gtest.cpp). */
    ASSERT_TRUE(host_eval(h, "p.postMessage('ping'); 'sent'", &out));
    ASSERT_TRUE(host_poll_until_value(h, "p2got", "ping", &out)) << "got: " << out;

    /* Reverse: p2.postMessage('pong') -> p.onmessage -> poll pgot */
    ASSERT_TRUE(host_eval(h,
        "p.onmessage = function(e){ globalThis.pgot = e.data; };\n"
        "p2.postMessage('pong'); 'sent'", &out));
    ASSERT_TRUE(host_poll_until_value(h, "pgot", "pong", &out)) << "got: " << out;

    /* The multi-hop port should rebuild same-thread entanglement with port2 (_peerThread === 'local') */
    ASSERT_TRUE(host_value(h,
        "p._peerThread === 'local' ? 'entangled' : String(p._peerThread)", &out));
    EXPECT_NE(std::string::npos, out.find("entangled")) << "got: " << out;
    host_destroy(h);
}

// worker self-close (close() in the script): requests termination of its own thread
// (pal.workerClose -> qz_worker_terminate), the parent runtime is unaffected; after
// self-close the parent's w.terminate() (on an exited worker) is silently safe, and
// parent teardown join neither crashes nor double-frees.
TEST(worker_, self_close) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    /* the worker reports one message first, then close() terminates itself */
    ASSERT_TRUE(host_eval(h,
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_selfclose.js');\n"
        "w.onmessage = function(e){ postMessage({v: e.data}); };\n"
        "'started'", &out));

    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("\"v\"")) << "got: " << out;
    EXPECT_NE(std::string::npos, out.find("before-close")) << "got: " << out;

    /* after self-close the parent-side terminate does not throw (worker is shutting_down, dropped silently) */
    ASSERT_TRUE(host_value(h, "w.terminate(); 'ok'", &out));
    EXPECT_NE(std::string::npos, out.find("ok")) << "got: " << out;
    host_destroy(h);
}

/* ================================================================
 * A2 robustness: transferable error paths
 * ================================================================ */

// a duplicate object in the transfer list -> DataCloneError; on exception the original buffer is not detached
// (Web semantics: a throwing postMessage has no side effects).
TEST(worker_, transfer_duplicate_throws_no_detach) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_echo.js');\n"
        "'started'", &out));

    ASSERT_TRUE(host_value(h,
        "var ab = new ArrayBuffer(4); var caught = '';\n"
        "try { w.postMessage(ab, [ab, ab]); } catch (e) { caught = e.name; }\n"
        "JSON.stringify([caught, ab.byteLength])", &out));
    EXPECT_NE(std::string::npos, out.find("[\"DataCloneError\",4]")) << "got: " << out;
    host_destroy(h);
}

// a non-transferable object (plain object) in the transfer list -> DataCloneError, the message is not sent.
TEST(worker_, transfer_nontransferable_throws) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_echo.js');\n"
        "var got = 'none';\n"
        "w.onmessage = function(e){ got = e.data; };\n"
        "'started'", &out));

    ASSERT_TRUE(host_value(h,
        "var caught = ''; var sent = true;\n"
        "try { w.postMessage({a:1}, [{}]); } catch (e) { caught = e.name; sent = false; }\n"
        "JSON.stringify([caught, sent, got])", &out));
    EXPECT_NE(std::string::npos, out.find("[\"DataCloneError\",false,\"none\"]")) << "got: " << out;
    host_destroy(h);
}

// an already-detached ArrayBuffer in the transfer list -> DataCloneError (the original
// reference is no longer transferable), the buffer stays detached.
TEST(worker_, transfer_detached_buffer_throws) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_echo.js');\n"
        "'started'", &out));

    ASSERT_TRUE(host_value(h,
        "var ab = new ArrayBuffer(4);\n"
        "w.postMessage(ab, [ab]);\n"
        "var caught = '';\n"
        "try { w.postMessage('x', [ab]); } catch (e) { caught = e.name; }\n"
        "JSON.stringify([caught, ab.byteLength])", &out));
    EXPECT_NE(std::string::npos, out.find("[\"DataCloneError\",0]")) << "got: " << out;
    host_destroy(h);
}

/* ================================================================
 * A2 robustness: Worker lifecycle error paths
 * ================================================================ */

// an invalid URL (not file://) and a nonexistent file -> new Worker throws; a failed
// construction does not take a slot, and later normal worker spawns communicate fine.
TEST(worker_, constructor_bad_url_then_recovery) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_value(h,
        "var e1 = ''; var e2 = '';\n"
        "try { new Worker('http://x/y.js'); } catch (err) { e1 = err.name; }\n"
        "try { new Worker('file:///nonexistent-qzjs-a2.js'); } catch (err) { e2 = err.name; }\n"
        "JSON.stringify([e1, e2])", &out));
    /* http:// invalid URL -> Error (loadScript validation); nonexistent file -> TypeError
       (passthrough of the underlying fsReadSync error). Both abort construction and take no slot. */
    EXPECT_NE(std::string::npos, out.find("[\"Error\",\"TypeError\"]")) << "got: " << out;

    /* after the failed construction the runtime still works: spawn an echo worker round trip */
    ASSERT_TRUE(host_eval(h,
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_echo.js');\n"
        "w.onmessage = function(e){ postMessage({v: e.data}); };\n"
        "w.postMessage('recover');\n"
        "'started'", &out));
    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("\"v\":\"recover\"")) << "got: " << out;
    host_destroy(h);
}

// after terminate, postMessage is dropped silently (no throw, no crash); a repeated terminate is safe too;
// the parent runtime keeps evaluating normally.
TEST(worker_, post_after_terminate_safe) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_idle.js');\n"
        "'started'", &out));

    ASSERT_TRUE(host_value(h,
        "w.postMessage('x'); w.terminate();\n"
        "var caught = '';\n"
        "try { w.postMessage('y'); w.terminate(); } catch (err) { caught = err.name; }\n"
        "JSON.stringify([caught, 2 + 2])", &out));
    EXPECT_NE(std::string::npos, out.find("[\"\",4]")) << "got: " << out;
    host_destroy(h);
}

// the parent's onmessage handler throws: the worker survives, and later messages are still handled after the handler is replaced.
TEST(worker_, handler_throw_worker_survives) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_echo.js');\n"
        "w.onmessage = function(e){ throw new Error('handler-boom'); };\n"
        "w.postMessage('a');\n"
        "'started'", &out));

    /* A throwing handler does not kill the worker: after swapping handlers 'b' echoes normally.
       Note the echo of 'a' may reach the parent only after the swap (cross-thread race) and be
       sent back as {v:'a'} by the new handler -- skip it; 'b' arriving proves the worker survived. */
    ASSERT_TRUE(host_eval(h,
        "w.onmessage = function(e){ postMessage({v: e.data}); };\n"
        "w.postMessage('b');\n"
        "'swapped'", &out));
    bool gotB = false;
    for (int i = 0; i < 4 && !gotB; i++) {
        if (!host_wait_msg(h, &out, 5000)) break;
        gotB = out.find("\"v\":\"b\"") != std::string::npos;
    }
    ASSERT_TRUE(gotB) << "worker did not survive or the echo is missing, last: " << out;
    host_destroy(h);
}

// the worker throws while running (timer callback): self.onerror catches it and reports to the parent; the
// worker does not die, and later messages are still handled. Covers the async error path (not a top-level throw).
TEST(worker_, async_error_self_onerror_survives) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_async_error.js');\n"
        "w.onmessage = function(e){ postMessage(e.data); };\n"
        "w.postMessage('boom-later');\n"
        "'started'", &out));

    /* 'scheduled' first, then the timer throws -> self.onerror reports */
    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("scheduled")) << "got: " << out;
    /* 'scheduled' first, then the timer throws -> self.onerror reports {workerErr:...}
       (forwarded by the parent's w.onmessage via postMessage(e.data)) */
    ASSERT_TRUE(host_wait_msg(h, &out, 10000));
    EXPECT_NE(std::string::npos, out.find("\"workerErr\":\"async-boom\"")) << "got: " << out;

    /* the worker does not die: later messages still echo */
    ASSERT_TRUE(host_poll_until_value(h,
        "(function(){ w.postMessage('ping'); return 'sent'; })()",
        "sent", &out));
    ASSERT_TRUE(host_wait_msg(h, &out, 10000));
    EXPECT_NE(std::string::npos, out.find("alive:ping")) << "got: " << out;
    host_destroy(h);
}

/* ================================================================
 * A2 stress
 * ================================================================ */

// stress: 4 workers x 20 messages flooded, all echoed and the content is not scrambled.
TEST(worker_, stress_multi_worker_flood) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "globalThis.seen = []; globalThis.n = 0;\n"
        "globalThis.ws = [];\n"
        "for (var i = 0; i < 4; i++) {\n"
        "  var wi = new Worker('file://" TEST_DIR "/worker_echo.js');\n"
        "  wi.onmessage = function(e){ n++; seen.push(e.data); };\n"
        "  ws.push(wi);\n"
        "}\n"
        "for (var r = 0; r < 20; r++)\n"
        "  for (var k = 0; k < 4; k++)\n"
        "    ws[k].postMessage('w' + k + '-m' + r);\n"
        "'flooded'", &out));

    ASSERT_TRUE(host_poll_until_value(h, "String(n)", "80", &out));
    ASSERT_TRUE(host_value(h,
        "var exp = [];\n"
        "for (var r = 0; r < 20; r++) for (var k = 0; k < 4; k++) exp.push('w' + k + '-m' + r);\n"
        "JSON.stringify(exp.sort().join('|') === seen.sort().join('|'))", &out));
    EXPECT_NE(std::string::npos, out.find("true")) << "got: " << out;
    host_destroy(h);
}

// stress: 30 rounds of an ArrayBuffer transfer round-trip chain. The parent detaches immediately after
// sending; the worker clones the echo back; content is checked every round for scrambling.
TEST(worker_, stress_transfer_roundtrip_chain) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "globalThis.wt = new Worker('file://" TEST_DIR "/worker_echo.js');\n"
        "globalThis.tn = 0; globalThis.tbad = '';\n"
        "globalThis.sendNext = function () {\n"
        "  var ab = new ArrayBuffer(4);\n"
        "  new Uint8Array(ab).set([tn + 1, 0, 0, 0]);\n"
        "  wt.postMessage(ab, [ab]);\n"
        "  if (ab.byteLength !== 0) tbad = 'not-detached-' + tn;\n"
        "};\n"
        "wt.onmessage = function(e){\n"
        "  tn++;\n"
        "  if (!(e.data instanceof ArrayBuffer) || e.data.byteLength !== 4) { tbad = 'shape-' + tn; return; }\n"
        "  if (new Uint8Array(e.data)[0] !== tn) { tbad = 'content-' + tn; return; }\n"
        "  if (tn < 30) sendNext();\n"
        "};\n"
        "sendNext();\n"
        "'chained'", &out));

    ASSERT_TRUE(host_poll_until_value(h,
        "tn + ':' + (tbad || 'ok')", "30:ok", &out));
    host_destroy(h);
}

// localStorage is mounted only in the parent runtime, not in workers (conservative Web Storage default:
// workers have no DOM, and each worker is an independent JSRuntime with independent state).
TEST(worker_, localStorage_not_mounted) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);
    std::string out;
    ASSERT_TRUE(host_eval(h,
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_localstorage.js');\n"
        "w.onmessage = function(e){ postMessage({ls: e.data.ls}); };\n"
        "'started'", &out));
    ASSERT_TRUE(host_wait_msg(h, &out));   /* wait for the worker's report */
    EXPECT_NE(std::string::npos, out.find("\"ls\":\"undefined\"")) << "got: " << out;
    host_destroy(h);
}

// ── M-P3: MessagePort cross-endpoint routing ──────────────────────────────
// sibling relay: ch.port1 -> w1, ch.port2 -> w2 (each worker holds one end). A message w1 sends
// over its port targets port2 in w2 -- the mainRT is the LCA of both, so it must forward the message
// from w1 to w2 by the frame header's dest endpoint (the 8.2 routing-table semantics; the THREAD backend uses the same JS routing).
TEST(worker_, port_sibling_relay) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var ch = new MessageChannel();\n"
        "globalThis.w1 = new Worker('file://" TEST_DIR "/worker_port_sibling_send.js');\n"
        "globalThis.w2 = new Worker('file://" TEST_DIR "/worker_port_sibling_recv.js');\n"
        "w2.onmessage = function(e){ postMessage({relay: e.data}); };\n"
        "w2.postMessage('init', [ch.port2]);\n"
        "w1.postMessage('init', [ch.port1]);\n"
        "'started'", &out));

    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_NE(std::string::npos, out.find("recv:sib-hello")) << "got: " << out;
    host_destroy(h);
}

// id-collision regression (8.2): when a worker's own MessageChannel coexists with a port transferred from the parent,
// building the table by local id alone overwrites entries (under process isolation each process's ids start at 1). Assert both sides can
// send/receive: the transferred port echoes normally, and the worker's own channel also receives its own message.
TEST(worker_, port_endpoint_identity_no_collision) {
    HostCtx *h = host_create();
    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var ch = new MessageChannel();\n"
        "globalThis.log = [];\n"
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_port_own_channel.js');\n"
        "ch.port2.onmessage = function(e){\n"
        "  log.push(String(e.data));\n"
        "  if (String(e.data).indexOf('echo:') !== 0) ch.port2.postMessage('ping');\n"
        "};\n"
        "w.postMessage('init', [ch.port1]);\n"
        "'started'", &out));

    /* Expected sequence: on the transferred port, 'ready' first, then one round trip (if the worker's own channel
     * overwrote the table entry, the second round gets no reply and the poll times out). */
    ASSERT_TRUE(host_poll_until_value(h, "log.join('|')",
        "ready|echo:ping|own=self", &out)) << "got: " << out;
    host_destroy(h);
}
// endpoint-death table cleanup (8.2 failure semantics): after the worker terminates, the parent-side peer port receives one error
// event; afterwards postMessage is dropped silently (the spec semantics after terminate), with no throw.
TEST(worker_, port_endpoint_dead_notifies_peer) {
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    std::string out;
    ASSERT_TRUE(host_eval(h,
        "var ch = new MessageChannel();\n"
        "globalThis.errs = 0; globalThis.ready = 0;\n"
        "ch.port2.addEventListener('error', function(){ errs++; });\n"
        "ch.port2.onmessage = function(){ ready = 1; };\n"
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_port.js');\n"
        "w.postMessage('init', [ch.port1]);\n"
        "'started'", &out));

    /* the worker gets the port, replies 'ready' over it -> endpoint established, now terminate */
    ASSERT_TRUE(host_poll_until_value(h, "String(ready)", "1", &out));
    ASSERT_TRUE(host_value(h, "w.terminate(); 'errs=' + errs", &out));
    EXPECT_NE(std::string::npos, out.find("errs=1")) << "got: " << out;

    ASSERT_TRUE(host_value(h,
        "try { ch.port2.postMessage('after-death'); 'no-throw'; }\n"
        "catch (e) { 'throw:' + e.message; }", &out));
    EXPECT_NE(std::string::npos, out.find("no-throw")) << "got: " << out;
    host_destroy(h);
}

// ── worker inherits the parent runtime's CA trust store (qz_add_ca_pem) ────
// A worker is an independently calloc'ed qz_t and shares no parent runtime state; without explicit inheritance,
// fetch inside the worker against a private-CA site reports X509 verification failed, while a PROCESS-backend
// worker gets it via QZ_CA_FILE -- the two backends behave differently (a silent degradation).
//
// Assert the inherited **content**, not that a call happened: put the PEM into the parent rt, bring a worker up,
// then check the worker's own rt ca_pem really carries that PEM. worker_echo.js sends one
// message back; use it to confirm the worker really ran (otherwise "the worker did not start" would masquerade as "inheritance failed").
TEST(worker_, inherits_ca_trust_store_from_parent)
{
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    /* Parent runtime gets a CA (the fixture certificate; this case only cares whether the content is
     * passed down -- parsing correctness is test_tls_ca_gtest's job). */
    const char *pem =
        "-----BEGIN CERTIFICATE-----\n"
        "MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEAtest\n"
        "-----END CERTIFICATE-----\n";
    ASSERT_EQ(0, qz_add_ca_pem(h->rt, pem));
    ASSERT_GT(h->rt->ca_pem_len, 0u);

    /* start a worker: it posts back, proving it really ran. */
    std::string out;
    const char *spawn_js =
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_echo.js');\n"
        "w.onmessage = function(e){ globalThis.__got = e.data; };\n"
        "0";
    host_eval(h, spawn_js, &out);
    for (int i = 0; i < 30 && !h->rt->workers[0]; i++) host_poll_sleep();
    for (int i = 0; i < 30; i++) host_poll_sleep();

    ASSERT_NE(nullptr, h->rt->workers[0]) << "worker was not created, inheritance cannot be verified";
    qz_worker_t *w = h->rt->workers[0];
    ASSERT_NE(nullptr, w->self);

    /* Core assertion: the worker's rt really carries the parent's CA content. */
    ASSERT_NE(nullptr, w->self->ca_pem) << "worker rt did not inherit the CA trust store";
    ASSERT_GT(w->self->ca_pem_len, 0u);
    EXPECT_EQ(h->rt->ca_pem_len, w->self->ca_pem_len);
    EXPECT_STREQ(h->rt->ca_pem, w->self->ca_pem);

    host_destroy(h);
}

// ── wait_idle accounts for the worker's in-flight async work ─────────────
// A worker has its **own uv_loop**: the parent's qz_loop_idle() only sees rt's own loop; fetch/timer work
// started inside the worker hangs on the worker's loop, invisible to the parent -> wait_idle tears down
// early and the worker's async results are silently dropped (symptom: when the worker script only does fetch,
// the parent receives no message at all).
//
// Fix: the worker computes busy on its own thread and publishes an atomic bit; the parent's qz_loop_idle reads it,
// and when the worker goes busy->idle it uv_async_send's the parent's loop (the parent's uv_run blocks with no
// active handles, and wait_idle's single wake-up is not enough to make it re-evaluate).
//
// This case asserts the parent does **not** judge idle while the worker still has in-flight async work.
TEST(worker_, parent_stays_busy_while_worker_has_pending_async_work)
{
    HostCtx *h = host_create();
    ASSERT_NE(nullptr, h);

    /* the worker starts a 40ms timer: before it fires, the parent must judge busy.
     * Advance a few rounds with host_poll_sleep, checking the busy bit each round. */
    const char *spawn_js =
        "globalThis.w = new Worker('file://" TEST_DIR "/worker_idle_probe.js');\n"
        "0";
    std::string out;
    host_eval(h, spawn_js, &out);

    int saw_busy = 0;
    for (int i = 0; i < 200 && !saw_busy; i++) {
        host_poll_sleep();
        qz_worker_t *w = h->rt->workers[0];
        if (w && __atomic_load_n(&w->busy, __ATOMIC_ACQUIRE)) saw_busy = 1;
    }
    EXPECT_TRUE(saw_busy) << "the busy bit was never set while the worker's timer was in flight --"
                            "the parent would go idle early and drop the worker's async results";

    host_destroy(h);
}
