# websocket — WebSocket echo server

Demonstrates `serve()`'s `ws` routes: `/echo` upgrades to WebSocket and `onmessage` echoes.
The WebSocket protocol is implemented in the pure-JS application layer — qzjs only provides listen + upgrade + frame send/receive primitives.

## Running

```bash
./build/qzjs examples/websocket/websocket.js
```

The server listens on `ws://127.0.0.1:19000/echo`. In another terminal, connect with any client:

```bash
# needs the ws package (npm i ws)
node -e '
const W = require("ws");
const w = new W("ws://127.0.0.1:19000/echo");
w.on("open", () => w.send("hello"));
w.on("message", d => { console.log("echo:", d.toString()); process.exit(0); });
'
```

## Expected output

Server:

```
WebSocket echo server @ ws://127.0.0.1:19000/echo
client connected /echo
  received: hello
client disconnected
```

Client: `echo: echo: hello`

## Key points

- `serve({port, ws: {'/echo': handler}}, httpHandler)`: `ws` routes match by path and upgrade on a hit;
  HTTP requests that don't match a ws route fall through to the second argument `httpHandler`.
- Four events: `conn.onopen` / `onmessage` / `onclose` / `onerror`.
- For text frames `ev.data` is a string, for binary frames a `Uint8Array` — the example branches on the type.
- The port is hardcoded at the top of the file: `const PORT = 19000`.
- The protocol capabilities go beyond echo: fragmentation, subprotocol negotiation, and permessage-deflate are all implemented.

## Related docs

- [JS API: WebSocket](/js-api/websocket)
- [JS API: serve](/js-api/serve) — HTTP / WS / gRPC server
