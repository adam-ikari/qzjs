# grpc-hello — self-connecting gRPC in four shapes

In a single process, `serve()` starts a gRPC server (h2c cleartext, no certificates), then a client connects to itself,
runs each of the four RPC shapes once, and checks the results:

| Shape | RPC | Form |
|---|---|---|
| unary | `Echo` | one request → one response |
| server streaming | `CountUp` | one request → N responses in a row |
| client streaming | `Collect` | N requests in a row → one response |
| bidirectional streaming | `Chat` | N requests in a row → N responses in a row |

## Running

**Requires a `QZ_WITH_GRPC=ON` build** (with the default OFF the gRPC stack is not in the bundle at all):

```bash
cmake -B build_grpc -DCMAKE_BUILD_TYPE=Release -DQZ_WITH_GRPC=ON
cmake --build build_grpc --target qz_cli qz_rt --parallel
./build_grpc/qzjs examples/grpc-hello/grpc-hello.js
```

## Expected output

```
[grpc] ok   unary Echo  →  {"text":"echo: hi qzjs"}
[grpc] ok   server-stream CountUp  →  [1,2,3]
[grpc] ok   client-stream Collect  →  {"total":6}
[grpc] ok   bidi Chat  →  [{"text":"reply-a","seq":1},...]
[grpc] all four shapes done: 4 passed / 0 failed
```

## Key points

- `grpc.loadProto(text)` parses a minimal proto3 and returns a method registry; use
  `reg.service(...)` / `svc.method(...)` to get method handles.
- **The server handler contract differs by shape**:
  - unary → a plain function receiving `call.request` and returning a response object
  - server streaming → `async function*`, each `yield`ed item is a response message
  - client streaming → receives the full request array `call.request` and returns a single response
  - bidirectional streaming → receives the full request array and returns the whole response array
- **Client side**: `invoke` / `invokeStream` / `invokeClientStream` / `invokeBidi`.
  The last three are Promise style, "send the whole request stream → receive the whole response stream".
- `createInsecureChannel()` is cleartext h2c; the server's `serve({port, grpc})` sniffs
  the 24-byte h2 preface and switches automatically, no TLS needed. For the TLS variant see the test
  `test/grpc_server_tls_e2e.mjs` (ALPN h2).
- The port is `var PORT = 18090` at the top of the file.

## Related docs

- [JS API: grpc](/js-api/grpc) — complete client and server API
- [JS API: serve](/js-api/serve) — `serve({grpc})` dispatch
