---
title: performance
description: The performance API in qzjs — performance.now() for high-resolution timestamps and performance measurement.
---

# performance

High-resolution time measurement API. Provides `now()`, `timeOrigin`, and `mark()`/`measure()` for performance profiling.

## Global

| Global | Type | Description |
|--------|------|-------------|
| `performance` | `Performance` | Time measurement interface |
| `PerformanceObserverEntryList` | `object` | Entry list handed to PerformanceObserver callbacks (`getEntries*`) |

## performance.now()

Returns a high-resolution timestamp in milliseconds (with microsecond precision) relative to the runtime start.

```js
let start = performance.now();

// ... do work ...

let elapsed = performance.now() - start;
console.log(`Operation took ${elapsed.toFixed(3)}ms`);
```

The returned value is a `DOMHighResTimeStamp` (double-precision float). It's relative to `performance.timeOrigin`.

## performance.timeOrigin

Always `0` in qzjs: `now()` is already relative to the runtime's high-resolution clock origin, and no wall-clock epoch is tracked.

```js
performance.timeOrigin + performance.now(); // NOT equivalent to Date.now()
```

## performance.mark(name)

Record a named timestamp:

```js
performance.mark('start-work');

// ... do work ...

performance.mark('end-work');
```

## performance.measure(name, startMark?, endMark?)

Measure the duration between two marks:

```js
performance.mark('a');
// ... work ...
performance.mark('b');

let measure = performance.measure('work', 'a', 'b');
console.log('Duration:', performance.getEntriesByName('work')[0].duration, 'ms');

// Without marks: measures since timeOrigin
let fullTime = performance.measure('total');
```

### measure() Return

`measure()` returns `undefined`. The recorded entry is kept and can be read back with `performance.getEntriesByName('work')`:

```js
{
    name: 'work',
    entryType: 'measure',
    startTime: 1234.567,
    duration: 456.789
}
```

## Performance Measurement Pattern

```js
function benchmark(fn, iterations = 1000) {
    let start = performance.now();

    for (let i = 0; i < iterations; i++) {
        fn();
    }

    let total = performance.now() - start;
    return {
        total: total,
        avg: total / iterations,
        opsPerSec: iterations / (total / 1000)
    };
}

let result = benchmark(() => {
    crypto.getRandomValues(new Uint8Array(32));
});
console.log(`${result.opsPerSec.toFixed(0)} ops/sec`);
```

## Notes

- Uses the platform's high-resolution monotonic clock (`pal.hrtime`), falling back to millisecond `pal.timeNow()`
- `now()` returns milliseconds as a double, so sub-millisecond precision is preserved when `hrtime` is available
- `performance.now()` is monotonic (never goes backwards)
- `mark()`, `measure()`, `getEntries()`, `getEntriesByName()`, `getEntriesByType()`, `clearMarks()` and `clearMeasures()` are implemented
- `PerformanceObserver` exists but dispatches synchronously (delivered inside `mark()`/`measure()`, not as a microtask)
- No `performance.clearResourceTimings()`, `performance.toJSON()`, `performance.memory` or `performance.timing`
