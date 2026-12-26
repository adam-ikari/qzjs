# worker — Web Worker on an independent carrier

The parent runtime creates a worker on an **independent carrier** with `new Worker('file://.../worker.js')`,
communicating both ways via `postMessage` (structured cloning). The carrier depends on the compile model: ISOLATED
(default) is a **separate process** (`QZ_WORKER_BACKEND_PROCESS`, the M-P1 mechanism), while a THREAD build
is a **real thread** (`QZ_WORKER_BACKEND_THREAD`). Neither is the parent thread itself.

## Building and running

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DQZ_BUILD_EXAMPLES=ON
cmake --build build --target qz_worker
./build/examples/worker/qz_worker
```

The worker script path is a `file://` absolute path injected at build time (`QZ_WORKER_SCRIPT`),
so the program does not care about cwd.

## Expected output

```
worker created
parent thread received worker echo: ping from parent
[host] received: {"from":"parent","got":"ping from parent"}
[host] done.
```

## Key points

- `Worker` accepts only `file://` URLs; http(s) script URLs are not supported.
- `postMessage` uses structured cloning — objects are passed by value, references are not shared.
- The worker runs on an independent carrier (ISOLATED=process / THREAD=thread, chosen by `qz_config_t.worker_backend`): parallel computation does not block the parent runtime's event loop. Saying "workers are real threads" is wrong in the default ISOLATED build.
- The parent script runs in the main RT process; the worker's echo goes through the parent JS into the host's `postMessage` mailbox,
  which the host consumes via `qz_recv_message` — the library never calls host callbacks, same
  contract in both process models. The example uses a timed recv window to wait for the round trip to complete.
- For orchestrating multiple workers in parallel see [`worker-orchestrate`](../worker-orchestrate).

## Related docs

- [JS API: worker](/js-api/worker) — the complete `Worker` API
- [Multi-Context](/guide/multi-context) — worker and context isolation
