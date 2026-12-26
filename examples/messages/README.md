# messages — JSON request/response state machine

Demonstrates qzjs's core architecture: the host and the runtime communicate only through JSON messages. The example runs one
"request-response" state machine — the host sends three commands, `echo` / `add` / `date`, the JS
`onmessage` dispatches on the `cmd` field and replies, and the host prints each reply from the mailbox.

- Host → JS: `qz_post_message(rt, json, len)` (thread-safe, callable from any thread)
- JS → host: `postMessage(value)` lands in the per-rt **mailbox** (FIFO), consumed by the host
  with `qz_recv_message` — the library calls no host callback, the consuming thread is up to the host

## Building and running

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DQZ_BUILD_EXAMPLES=ON
cmake --build build --target qz_messages
./build/examples/messages/qz_messages
```

## Expected output

```
[host]  received: {"ready":true}
[host]  send:  {"cmd":"echo","text":"hello from host"}
[host]  received: {"ok":true,"echo":"hello from host"}
[host]  send:  {"cmd":"add","a":20,"b":22}
[host]  received: {"ok":true,"sum":42}
[host]  send:  {"cmd":"date"}
[host]  received: {"ok":true,"date":"..."}
[host]  send:  {"cmd":"bogus"}
[host]  received: {"ok":false,"error":"unknown cmd: bogus"}
[host]  runtime destroyed
```

## Key points

- **You define the event contract**: qzjs only carries JSON; the meaning of the `cmd` field and the
  `ok` shape of replies are application-layer conventions. Keeping the same event table on both ends in sync is enough (see
  the "two-end event dispatch" section of [Host Integration](/guide/host-integration)).
- **Consumption belongs to the host**: on which thread and at what pace `qz_recv_message` is called is entirely
  up to the host; for the single-consumer rule (only one thread receives at a time) see the mailbox section of `qzjs.h`.
  Unconsumed messages are released with the mailbox at `qz_destroy`.
- Unknown commands take the `ok:false` branch, showing that the error path is a message too.
- The example drains the mailbox with a timed `qz_recv_message` window while waiting for round trips (woken via poll internally).
  A real host can simply plug the readable fd from `qz_message_fd(rt)` into its own event loop, with no
  extra thread.

## Related docs

- [Host Integration](/guide/host-integration) — message contract, dispatch on both ends
- [JS Execution](/guide/execution) — `initial_script` and `onmessage`
