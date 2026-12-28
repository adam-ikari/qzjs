# hello — minimal embedding example

Create a runtime → execute JS → exchange messages both ways between host and JS → destroy. The whole example is a single
C file, the smallest runnable form for embedding qzjs into a host program.

The core contract it demonstrates: **the host and the runtime communicate only through JSON messages**.

- Host → JS: `qz_post_message(rt, json, len)` (thread-safe)
- JS → host: `postMessage(value)` lands in a per-rt **mailbox** (FIFO), which the host consumes with
  `qz_recv_message(rt, &json, &len, timeout_ms)` — the library never calls any host
  callback, so the consuming thread and timing are entirely up to the host (the same contract in both process models)

## Building and running

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DQZ_BUILD_EXAMPLES=ON
cmake --build build --target qz_hello
./build/examples/hello/qz_hello
```

## Expected output

```
hello from qzjs!
JS received host message: {"cmd":"ping"}
[host] received JS message: {"greeting":"hello from JS","ts":...}
[host] sending message to JS: {"cmd":"ping"}
[host] received JS message: {"reply":"pong"}
[host] runtime destroyed
```

## Key points

- `qz_config_init(&cfg)` initializes (it fills the ABI-gating fields `struct_size` /
  `abi_version`; a zero-initialized `= {0}` is rejected by `qz_create` as an ABI mismatch —
  making "forgot to declare the version" fail immediately during development); the config has no callback fields at all
  — outbound messages go through the mailbox, and `qz_recv_message` is the only consumption entry point (paired with
  `qz_free_message` to free and `qz_message_fd` to get the wakeup fd).
- `cfg.initial_script` is JS executed at startup; `onmessage` is the JS-side receive entry point.
- The example drains the mailbox with the simplest approach, polling
  `qz_recv_message` on a timer (it wakes via poll internally, so it does not burn
  CPU). If the host already has an event loop, plug in the fd returned by `qz_message_fd(rt)` and
  consume using the three-step protocol described in the header file comments; no extra thread is needed.
- `qz_create` returns `NULL` on failure; the example checks this per the contract.
- Use `QZ_RT_SERVER_PATH` (injected by the build system) to tell the example where to find `qzjs-rt`; the default
  process model is ISOLATED, with the runtime running in a separate process.

## Related docs

- [Quick Start](/guide/quickstart) — build and embed from scratch
- [Host Integration](/guide/host-integration) — message contract and event dispatch on both sides
- [Runtime Lifecycle](/guide/lifecycle) — `qz_create` / `qz_destroy` semantics
