/* qzjs example: gRPC self-connect in four shapes (unary / server-streaming /
 * client-streaming / bidirectional-streaming)
 *
 * In a single process, serve() starts a gRPC server (h2c cleartext, no
 * certificates), then a client connects to itself, runs each of the four RPC
 * shapes once, and checks the results:
 *
 *   unary         Echo     one request → one response
 *   server-stream CountUp  one request → N responses in a row
 *   client-stream Collect  N requests in a row → one response
 *   bidi-stream   Chat     N requests in a row → N responses in a row
 *
 * Run (repository root; needs a QZ_WITH_GRPC=ON build, the example itself is
 * not part of the default build):
 *   ./build_grpc/qzjs examples/grpc-hello/grpc-hello.js
 *
 * Required capabilities (built into qzjs):
 *   grpc.loadProto(text)          — parse .proto → method registry
 *   grpc.createServer()/addService — gRPC server (handlers for the four shapes)
 *   grpc.createInsecureChannel()  — cleartext client
 *   invoke / invokeStream / invokeClientStream / invokeBidi
 */

/* Minimal proto: one service with four RPCs, exactly covering the four shapes */
var PROTO = `
syntax = "proto3";
package grpchello;

message EchoRequest  { string text = 1; }
message EchoReply    { string text = 1; }
message CountRequest { int32 to = 1; }        // count up to
message CountReply   { int32 n = 1; }         // current count value
message SumRequest   { int32 n = 1; }         // one addend
message SumReply     { int32 total = 1; }     // running sum
message ChatMessage  { string text = 1; int32 seq = 2; }

service Hello {
  rpc Echo   (EchoRequest)               returns (EchoReply) {}
  rpc CountUp(CountRequest)              returns (stream CountReply) {}
  rpc Collect(stream SumRequest)         returns (SumReply) {}
  rpc Chat   (stream ChatMessage)        returns (stream ChatMessage) {}
}
`;

var PORT = 18090;

/* ── 1) Parse the proto to get the method registry ── */
var reg = grpc.loadProto(PROTO);
var svc = reg.service('grpchello.Hello');
var Echo    = svc.method('Echo');
var CountUp = svc.method('CountUp');
var Collect = svc.method('Collect');
var Chat    = svc.method('Chat');

/* ── 2) Server: four handlers, one per addService contract shape ── */
var server = grpc.createServer();
server.addService(reg, {
  /* unary: receives one request object, returns one response object */
  Echo: function (call) {
    return { text: 'echo: ' + call.request.text };
  },
  /* server-streaming: an async generator, each yielded item is one response message */
  CountUp: async function* (call) {
    for (var i = 1; i <= call.request.to; i++) {
      yield { n: i };
    }
  },
  /* client-streaming: call.request is the fully collected request array, return a single response */
  Collect: function (call) {
    var total = 0;
    for (var i = 0; i < call.request.length; i++) total += call.request[i].n;
    return { total: total };
  },
  /* bidirectional streaming: collect the whole request array, return the whole response array */
  Chat: function (call) {
    var out = [];
    for (var i = 0; i < call.request.length; i++) {
      out.push({ text: 'reply-' + call.request[i].text, seq: call.request[i].seq });
    }
    return out;
  },
});

/* ── 3) Start the server + connect to itself ── */
var srv = serve({ port: PORT, grpc: server }, function () { return 'not-grpc'; });
var ch = grpc.createInsecureChannel('127.0.0.1:' + PORT);

var pass = 0, fail = 0;
function check(label, got, want) {
  var ok = JSON.stringify(got) === JSON.stringify(want);
  if (ok) pass++; else fail++;
  console.log('[grpc] ' + (ok ? 'ok  ' : 'FAIL') + ' ' + label + '  →  ' + JSON.stringify(got));
}

/* ── 4) Run each of the four shapes once and check ── */
(async function () {
  /* unary: Echo */
  var echo = await ch.invoke(Echo, { text: 'hi qzjs' });
  check('unary Echo', echo, { text: 'echo: hi qzjs' });

  /* server-streaming: CountUp, invokeStream collects everything at once, expecting 3 frames 1..3 */
  var up = (await ch.invokeStream(CountUp, { to: 3 })).map(function (m) { return m.n; });
  check('server-stream CountUp', up, [1, 2, 3]);

  /* client-streaming: Collect, expecting 1+2+3 = 6 */
  var sum = await ch.invokeClientStream(Collect, [{ n: 1 }, { n: 2 }, { n: 3 }]);
  check('client-stream Collect', sum, { total: 6 });

  /* bidirectional streaming: Chat, invokeBidi collects everything at once, expecting 3 requests ↔ 3 responses */
  var chat = await ch.invokeBidi(Chat, [
    { text: 'a', seq: 1 }, { text: 'b', seq: 2 }, { text: 'c', seq: 3 },
  ]);
  check('bidi Chat', chat, [
    { text: 'reply-a', seq: 1 },
    { text: 'reply-b', seq: 2 },
    { text: 'reply-c', seq: 3 },
  ]);

  srv.close();
  await ch.close();
  console.log('[grpc] all four shapes done: ' + pass + ' passed / ' + fail + ' failed');
})();
