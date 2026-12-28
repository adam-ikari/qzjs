# timers — timers and async driving

Demonstrates qzjs's event loop driving JS asynchrony: `setTimeout` / `setInterval` / `Promise`
advance on the libuv loop of qzjs's internal thread, and **the host does not need to drive them manually**.

## Running

```bash
./build/qzjs examples/timers/timers.js
```

## Expected output

```
setTimeout after 50ms: 50ms
  interval tick 1
  interval tick 2
  interval tick 3
Promise.all: A B
microtasks done
total: 181ms
```

(Timings vary by machine; the point is that each delay fires at its own configured value instead of being quantized to whole seconds.)

## Key points

- One round of each of the four async shapes: `setTimeout` wrapped in a Promise, `setInterval` with a counter then
  `clearInterval`, concurrent `Promise.all`, and microtasks after `await`.
- **Run a Release build**: builds with `QZ_BUILD_TESTS=ON` link qzjs against `mock_libuv`,
  whose idle path blocks on a fixed 1-second polling fallback, so timers are quantized to whole seconds and the
  elapsed time shows as 1000ms instead of 50ms. Real libuv builds are unaffected.
- The script exits automatically when done — the CLI goes idle and exits when there is no pending async work
  (`wait_idle` semantics), with no explicit `process.exit` needed.
- `performance.now()` provides a millisecond monotonic clock.

## Related docs

- [JS API: timers](/js-api/timers)
- [Event Loop](/guide/event-loop) — the libuv loop and microtask draining
