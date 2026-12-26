# qzjs fetch-proxy Example

Demonstrates the **outbound proxy** capability of qzjs `fetch()`: the `HTTP_PROXY` / `HTTPS_PROXY` /
`NO_PROXY` environment variables (including lowercase, `*` wildcards, and suffix matching). The proxy logic is
implemented transparently in the C layer — http uses an absolute-form request line (RFC 7230 §5.3.2), https goes through a
CONNECT tunnel followed by end-to-end TLS; the JS side is unaware and fetch is called the same way.

The example ships a minimal forwarding proxy written with `serve()` + `fetch()` (the protocol is in JS,
qzjs only provides the primitives), so it runs locally without any external proxy software.

## Running

```bash
# Build artifacts (skip if the repository root already has them)
cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j

# Terminal 1: start the forwarding proxy (in a clean environment, simulating a proxy on the network)
./build/qzjs examples/fetch-proxy/main.js proxy 18082

# Terminal 2: start the client + local origin server (with proxy environment variables)
HTTP_PROXY=http://127.0.0.1:18082 NO_PROXY=127.0.0.1,example.com \
  ./build/qzjs examples/fetch-proxy/main.js client
```

The client exits automatically when done; stop the proxy with `Ctrl-C`. Ports can be changed (ORIGIN_PORT is fixed at
18081; PROXY_PORT is given by the 2nd argument of the `proxy` role).

## Expected output

Terminal 2 (client):

```
[origin] GET /hello
[client] via-proxy : status=200  x-proxied-by=qzjs-fetch-proxy-example  body=origin-hello
[origin] GET /direct
[client] direct    : status=200  x-proxied-by=null  body=origin-hello
[client] internet  : status=200  len=<varies>  (NO_PROXY direct)   # when the network is available
[client] done
```

Terminal 1 (proxy):

```
[proxy] GET http://localhost:18081/hello  ->  http://127.0.0.1:18081/hello
```

Key points:

- The `via-proxy` response carries an `x-proxied-by` header — injected by the proxy when forwarding, proving the
  request went through the proxy; the proxy log also shows the target URL of the absolute-form request line.
- `direct` has `x-proxied-by=null` — `NO_PROXY=127.0.0.1` matches the suffix, so
  fetch bypasses the proxy and connects to the origin directly.
- The `internet` line demonstrates `NO_PROXY=…,example.com` domain suffix matching (direct
  external connection). https through a proxy requires a CONNECT tunnel: the minimal forwarding proxy in this example only
  implements plain-http forwarding; with a real proxy (squid etc.) just configure `HTTPS_PROXY` and
  TLS certificates are still verified against the origin. In an offline environment this line prints as unreachable, which is expected.

## Required capabilities (built into qzjs)

| Capability | Description |
|---|---|
| `HTTP_PROXY` / `HTTPS_PROXY` / `NO_PROXY` | fetch outbound proxy (C layer `src/io/uv_io.c`, including lowercase and `*` wildcards) |
| `serve({port}, handler)` | HTTP listening + responding (used by both origin and proxy) |
| `fetch` / `Response` / `URL` | client requests and absolute URL parsing |
| `globalThis.env` / `globalThis.arguments` | environment snapshot and script arguments injected by the CLI |
