// test_host_messaging_gtest.cpp -- direct tests for the host-messaging module (P2-10)
//
// Audit gap: polyfill/src/host-messaging.js (the postMessage / __qz_dispatch__ /
// onmessage trio) had zero direct tests before -- it was only tested indirectly via worker/bootstrap.
//
// Covered contract (host-observable behavior, not implementation details):
//   1. JS -> host outbound: postMessage(data) reaches message_cb as JSON
//      (objects/arrays/strings/numbers/null verbatim; undefined degrades to the bare text "undefined")
//   2. outbound error path: unserializable values (BigInt / circular references) throw TypeError synchronously,
//      and the host receives no envelope
//   3. host -> JS inbound: __qz_dispatch__(data, 0) dispatched by the bridge becomes a
//      MessageEvent 'message' (receivable by addEventListener, data verbatim)
//   4. onmessage property semantics: the setter replaces the old handler / null unregisters / coexisting with
//      addEventListener without double firing
//   5. a throwing handler -> reportError -> global error event; dispatch itself is not interrupted,
//      and later messages are delivered normally
//   6. the host sends bad JSON -> spec §5 error envelope {"type":"error","error":"bad-json"}
//      comes back to message_cb (a bridge contract, with host-messaging its JS-side entry)
//
// Infrastructure: the same host_create/host_eval/host_wait_msg as test_qz_gtest
// (mock_libuv, no network, ctest -L offline).
#include "test_host.h"
#include <cstring>
#include <string>

namespace {

class HostMessagingTest : public ::testing::Test {
protected:
    HostCtx *h = nullptr;

    void SetUp() override {
        h = host_create();
        ASSERT_NE(nullptr, h);
    }
    void TearDown() override { host_destroy(h); }
};

} /* namespace */

// ================================================================
// 1-2. JS -> host outbound: postMessage serialization contract + error path
// ================================================================

TEST_F(HostMessagingTest, PostMessageSerializesToHostCb) {
    std::string out;
    /* The first non-eval message returned by host_eval = the outbound envelope sent synchronously inside eval,
     * so evaluating "postMessage(X)" captures X's serialization directly. */
    ASSERT_TRUE(host_eval(h, "postMessage({a:1,b:[true,null,'x']})", &out));
    EXPECT_EQ(out, R"({"a":1,"b":[true,null,"x"]})") << out;

    ASSERT_TRUE(host_eval(h, "postMessage(42)", &out));
    EXPECT_EQ(out, "42") << out;

    ASSERT_TRUE(host_eval(h, "postMessage('str')", &out));
    EXPECT_EQ(out, R"("str")") << out;

    ASSERT_TRUE(host_eval(h, "postMessage(null)", &out));
    EXPECT_EQ(out, "null") << out;

    /* The bug this guards: when postMessage does not exist / is not wired (host-messaging not set up),
     * eval throws "postMessage is not defined" and host_eval returns false -- the
     * ASSERT above already catches that. This pins the serialization path: the bridge uses JS_JSONStringify,
     * so any key order/format change fails. */
}

TEST_F(HostMessagingTest, PostMessageUndefinedSendsBareText) {
    /* JSON.stringify(undefined) === undefined -> ToCString coerces to the bare text
     * "undefined" (not JSON). Host contract: distinguish "no message" from "sent undefined". */
    std::string out;
    ASSERT_TRUE(host_eval(h, "postMessage(undefined)", &out));
    EXPECT_EQ(out, "undefined") << out;
}

TEST_F(HostMessagingTest, PostMessageNonSerializableThrowsNothingSent) {
    std::string v;
    /* BigInt: forbidden by JSON.stringify -> TypeError thrown synchronously back to the caller */
    ASSERT_TRUE(host_value(h,
        "var r = 'ok';\n"
        "try { postMessage(1n); } catch (e) { r = 'threw:' + e; }\n"
        "r", &v));
    EXPECT_NE(std::string::npos, v.find("threw:TypeError")) << "got: " << v;

    /* Circular reference: also throws TypeError */
    ASSERT_TRUE(host_value(h,
        "var o = {}; o.self = o;\n"
        "var r = 'ok';\n"
        "try { postMessage(o); } catch (e) { r = 'threw:' + e; }\n"
        "r", &v));
    EXPECT_NE(std::string::npos, v.find("threw:TypeError")) << "got: " << v;

    /* The bug this guards: serialization failure swallowed -> the host waits forever without an error.
     * After the throw, message_cb must receive nothing (the inbox should be empty apart from the eval channel).
     * Probe with an echo command: if an error envelope were sent, it would come before the echo reply. */
    const char *echo = "{\"cmd\":\"echo\",\"data\":\"probe\"}";
    ASSERT_EQ(0, qz_post_message(h->rt, echo, strlen(echo)));
    std::string out;
    ASSERT_TRUE(host_wait_msg(h, &out));
    EXPECT_EQ(out, R"("probe")") << "serialization failure leaked a message: " << out;
}

// ================================================================
// 3. host -> JS inbound: __qz_dispatch__ -> MessageEvent
// ================================================================

TEST_F(HostMessagingTest, DispatchDeliversMessageEventToListener) {
    std::string v;
    ASSERT_TRUE(host_value(h,
        "var _got = [];\n"
        "addEventListener('message', function(ev){ _got.push(ev.data); });\n"
        "__qz_dispatch__({k: [1, 2]}, 0);\n"
        "JSON.stringify(_got)", &v));
    /* Inbound JSON (parsed and dispatched by the bridge) becomes MessageEvent.data verbatim.
     * The bug this guards: __qz_dispatch__ undefined (module not set up) -> all host messages lost,
     * reporting only bad-json; or data passed by reference without cloning and overwritten later. */
    EXPECT_NE(std::string::npos, v.find(R"([{"k":[1,2]}])")) << "got: " << v;

    /* The second dispatch arrives independently (events are not reused/overwritten) */
    ASSERT_TRUE(host_value(h,
        "__qz_dispatch__('second', 0);\n"
        "JSON.stringify(_got)", &v));
    EXPECT_NE(std::string::npos, v.find(R"([{"k":[1,2]},"second"])")) << "got: " << v;
}

TEST_F(HostMessagingTest, HostInboundJsonRoundTrip) {
    /* Full chain: qz_post_message (host thread) -> msgq -> bridge JSON parse ->
     * __qz_dispatch__ -> listener. The listener also receives eval commands, so assert on the first
     * non-eval message. */
    std::string v;
    ASSERT_TRUE(host_value(h,
        "globalThis._inbound = null;\n"
        "addEventListener('message', function(ev){ if (_inbound === null) _inbound = ev.data; });\n"
        "'ok'", &v));
    const char *json = "{\"ping\":{\"n\":3}}";
    ASSERT_EQ(0, qz_post_message(h->rt, json, strlen(json)));
    /* poll: each eval drives one loop iteration, and _inbound is non-null once the message is dispatched in wake_cb.
     * Note the eval command itself also triggers the listener, so the first _inbound may catch the eval command
     * or the host message -- but the host message is enqueued first and dispatched first. */
    ASSERT_TRUE(host_poll_until_value(h,
        "JSON.stringify(_inbound)", "\"ping\"", &v, 3000)) << "got: " << v;
}

// ================================================================
// 4. onmessage property semantics (EventTarget wiring)
// ================================================================

TEST_F(HostMessagingTest, OnmessageSetterReplacesAndNulls) {
    std::string v;
    ASSERT_TRUE(host_value(h,
        "globalThis.__seq = [];\n"
        "onmessage = function(e){ __seq.push('A' + JSON.stringify(e.data)); };\n"
        "__qz_dispatch__({n:1}, 0);\n"
        "onmessage = function(e){ __seq.push('B' + JSON.stringify(e.data)); };\n"
        "__qz_dispatch__({n:2}, 0);\n"
        "onmessage = null;\n"
        "__qz_dispatch__({n:3}, 0);\n"
        "JSON.stringify(__seq)", &v));
    /* The setter replaces the old handler (A only gets n:1, B gets n:2); null unregisters (n:3 is received by no one).
     * The bug this guards: the setter stacks registrations -> one message fires several times; null does not unregister -> cannot turn it off. */
    EXPECT_NE(std::string::npos,
              v.find(R"(["A{\"n\":1}","B{\"n\":2}"])")) << "got: " << v;
}

TEST_F(HostMessagingTest, OnmessageCoexistsWithAddEventListener) {
    std::string v;
    ASSERT_TRUE(host_value(h,
        "globalThis.__seq = [];\n"
        "addEventListener('message', function(e){ __seq.push('L'); });\n"
        "onmessage = function(e){ __seq.push('H'); };\n"
        "__qz_dispatch__('x', 0);\n"
        "onmessage = null;\n"
        "__qz_dispatch__('y', 0);\n"
        "JSON.stringify(__seq)", &v));
    /* onmessage and the listener coexist, each firing once; after null only the listener remains.
     * The bug this guards: onmessage evicts the listener or neither fires. */
    EXPECT_NE(std::string::npos, v.find(R"(["L","H","L"])")) << "got: " << v;
}

// ================================================================
// 5. handler exception -> reportError, dispatch not interrupted
// ================================================================

TEST_F(HostMessagingTest, HandlerErrorReportedNotFatal) {
    std::string v;
    ASSERT_TRUE(host_value(h,
        "globalThis.__errs = []; globalThis.__after = 'no';\n"
        "addEventListener('error', function(e){ __errs.push(e.message); });\n"
        "onmessage = function(){ throw new Error('handler-boom'); };\n"
        "__qz_dispatch__('x', 0);\n"
        "onmessage = null;\n"
        "__qz_dispatch__('y', 0);\n"
        "__after = 'yes';\n"
        "JSON.stringify([__errs, __after])", &v));
    /* The exception goes into the global error event (the reportError path), and later dispatches proceed normally.
     * The bug this guards: a handler exception bubbling up through dispatch blows up the bridge's dispatch loop. */
    EXPECT_NE(std::string::npos, v.find(R"([["handler-boom"],"yes"])")) << "got: " << v;
}

// ================================================================
// 6. host sends bad JSON -> spec §5 error envelope
// ================================================================

TEST_F(HostMessagingTest, BadJsonHostMessageYieldsErrorEnvelope) {
    ASSERT_EQ(0, qz_post_message(h->rt, "{not json", 9));
    std::string out;
    ASSERT_TRUE(host_wait_msg(h, &out));
    /* The bug this guards: bad JSON silently dropped (the host never knows) or a fragment fed to dispatch. */
    EXPECT_EQ(out, R"({"type":"error","error":"bad-json"})") << out;
}

// ================================================================
// 7. __qz_dispatch__ throws directly -> error envelope
// ================================================================

TEST_F(HostMessagingTest, DispatchThrowYieldsErrorEnvelope) {
    /* Covers __qz_dispatch__ being overridden to throw directly (bypassing onmessage's
     * try/catch wrapper): the exception bubbles to JS_Call in qz_dispatch_message,
     * and the bridge should deliver an error envelope instead of swallowing it silently. */
    std::string out;
    ASSERT_TRUE(host_eval(h,
        "globalThis.__qz_dispatch__ = function() { throw new Error('dispatch-boom'); }",
        &out));
    /* Now send a message -> the new __qz_dispatch__ throws directly -> error envelope */
    ASSERT_EQ(0, qz_post_message(h->rt, "{\"hello\":1}", 11));
    ASSERT_TRUE(host_wait_msg(h, &out)) << "no reply -- was the exception swallowed silently?";
    EXPECT_NE(std::string::npos, out.find("\"type\":\"error\"")) << out;
    EXPECT_NE(std::string::npos, out.find("dispatch-failed")) << out;
    EXPECT_NE(std::string::npos, out.find("dispatch-boom")) << out;
}

// ================================================================
// 8. OOM (uncatchable) punches through onmessage try/catch -> error envelope
// ================================================================

TEST(DispatchError, OomPunchesThroughTryCatchYieldsErrorEnvelope) {
    /* Covers OOM observability from constraint 3: memory_limit caps the heap -> a large allocation in onmessage
     * triggers OOM (an uncatchable error, same class as stack overflow) -> punches through onmessage's
     * try/catch -> bubbles to JS_Call in qz_dispatch_message -> error envelope.
     * If OOM fails twice (the envelope object cannot be built) it falls back to the static
     * {"type":"error","error":"out-of-memory"} frame. */
    HostCtx *h = host_create_limited(16u << 20);  /* 16 MiB */
    ASSERT_NE(nullptr, h);
    /* kTestBootstrap's onmessage evals code; the OOM punches through try/catch */
    std::string payload =
        "{\"cmd\":\"eval\",\"id\":1,\"code\":\"new ArrayBuffer(67108864)\"}";
    ASSERT_EQ(0, qz_post_message(h->rt, payload.data(), payload.size()));
    std::string out;
    ASSERT_TRUE(host_wait_msg(h, &out, 10000)) << "no reply -- was the OOM swallowed silently?";
    EXPECT_NE(std::string::npos, out.find("\"type\":\"error\"")) << out;
    bool has_oom = out.find("out-of-memory") != std::string::npos ||
                    out.find("out of memory") != std::string::npos;
    EXPECT_TRUE(has_oom) << out;
    host_destroy(h);
}
