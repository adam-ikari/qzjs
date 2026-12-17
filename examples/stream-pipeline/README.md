# stream-pipeline — Web Streams pipeline

Chaining data processing into a pipeline with standard Web Streams:

```
source → transform A → transform B → consume
ReadableStream → TransformStream → TransformStream → for await
```

## Running

```bash
./build/qzjs examples/stream-pipeline/pipeline.js
```

## Expected output

```
[pipe] 30
[pipe] 60
[pipe] 90
[pipe] 120
[pipe] 4 values in total, sum 300
```

The source produces 1..12, multiplies by 10 and only lets multiples of 3 through → 30/60/90/120, 4 values.

## Key points

- In `ReadableStream`'s `start(c)`, `c.enqueue(x)` pushes data and `c.close()` finishes.
- `TransformStream`'s `transform(chunk, c)` processes chunk by chunk; `flush(c)` finishes.
- `pipeThrough()` connects stages and returns the downstream readable, so it can be chained further.
- `for await (const v of stream)` consumes the final stream via async iterator.
- This API matches the browser/Node one, so pipeline code is portable.

## Related docs

- [JS API: streams](/js-api/streams)
- [JS API: compress](/js-api/compress) — `CompressionStream` plugs straight into the pipeline
