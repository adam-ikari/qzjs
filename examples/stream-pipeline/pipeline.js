/* qzjs example: stream pipeline (Web Streams)
 *
 * Demonstrates chaining data processing into a pipeline with standard Web Streams:
 *
 *   source → transform A → transform B → consume
 *   ReadableStream → TransformStream → TransformStream → for await
 *
 * Concepts:
 *   1. ReadableStream   — producer: enqueue data in start(), finish with close()
 *   2. TransformStream  — transform stage: process chunk by chunk in transform(), finish with flush()
 *   3. pipeThrough()    — connects stages, returns the downstream readable (can be chained further)
 *   4. for await        — consume the final stream with an async iterator
 *
 * Run (repository root):
 *   ./build/qzjs examples/stream-pipeline/pipeline.js
 *
 * Required capabilities (built into qzjs):
 *   ReadableStream / TransformStream / pipeThrough / Symbol.asyncIterator
 */

/* 1) Source: produce a stream of integers 1..12 */
var source = new ReadableStream({
  start: function (c) {
    for (var i = 1; i <= 12; i++) c.enqueue(i);
    c.close();
  },
});

/* 2) Transform A: multiply each number by 10 */
var timesTen = new TransformStream({
  transform: function (chunk, c) {
    c.enqueue(chunk * 10);
  },
});

/* 3) Transform B: pass only multiples of 3 (filter) */
var multipleOfThree = new TransformStream({
  transform: function (chunk, c) {
    if (chunk % 3 === 0) c.enqueue(chunk);
  },
});

/* 4) Consume: connect the pipeline, read with for await and sum */
var out = source.pipeThrough(timesTen).pipeThrough(multipleOfThree);

(async function () {
  var sum = 0;
  var count = 0;
  for await (var v of out) {
    console.log('[pipe] ' + v);
    sum += v;
    count++;
  }
  console.log('[pipe] ' + count + ' values in total, sum ' + sum);
})();
