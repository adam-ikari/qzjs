# worker-orchestrate — parallel orchestration of multiple workers

Use several real-thread Web Workers from a host script to compute in parallel, then aggregate once all reply:

1. **Parallel** — create 3 workers at once, each on its own thread without blocking the others
2. **Dispatch** — each worker gets a prime-counting task (different ranges)
3. **Aggregate** — once all workers reply, the parent thread summarizes and prints

## Running

```bash
# must run from the repository root: the worker script path is resolved against cwd
./build/qzjs examples/worker-orchestrate/orchestrate.js
```

## Expected output

```
[host] dispatching 3 tasks in parallel to separate workers...
[host] worker#1  [2, 50000] -> 5133 primes
[host] worker#2  [50001, 100000] -> 4459 primes
[host] worker#3  [100001, 150000] -> 4256 primes
[host] aggregate: 13848 primes in 2..150000
```

## Key points

- **One worker per task**: `new Worker(url)` creates a real thread, `w.postMessage(task)`
  dispatches; `w.onmessage` collects results, and the last reply triggers `aggregate()`.
- **The worker script path is resolved against cwd**: `file://examples/worker-orchestrate/task-worker.js`
  is a relative path. Running from another directory fails with `fsReadSync: cannot open` — change
  `WORKER_URL` if you change cwd, or just run from the repository root.
- **A guard timer for safety**: the qzjs CLI exits when there is no pending async work (`wait_idle` semantics).
  The example keeps the event loop alive with a 10s `guardTimer` while waiting for workers, and
  `clearTimeout` removes it after aggregation, so the process exits normally right after.
- **Explicit cleanup**: after aggregation each worker gets `w.terminate()`; the timeout branch terminates too,
  leaving no dangling threads.
- The computation runs in the worker with a `Uint8Array` sieve of Eratosthenes — `postMessage` uses structured cloning,
  so the `Uint8Array` is passed by value.

## Related docs

- [JS API: worker](/js-api/worker) — the complete `Worker` API
- [worker](../worker) — the simplest C-embedding example of a single worker
