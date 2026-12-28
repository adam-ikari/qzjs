/* qzjs example: timers and async
 *
 * Demonstrates qzjs's event loop driving JS asynchrony: setTimeout / setInterval / Promise
 * advance on the libuv loop of qzjs's internal thread (the host does not drive them).
 *
 * Run:
 *   ./build/qzjs examples/timers/timers.js
 */
(async () => {
  var t0 = performance.now();

  // 1) setTimeout + await (wrapped in a Promise)
  await new Promise(r => setTimeout(r, 50));
  console.log('setTimeout after 50ms:', (performance.now() - t0).toFixed(0) + 'ms');

  // 2) setInterval: clear after 3 ticks
  var n = 0;
  await new Promise((resolve) => {
    var id = setInterval(() => {
      n++;
      console.log('  interval tick', n);
      if (n >= 3) { clearInterval(id); resolve(); }
    }, 30);
  });

  // 3) Concurrent Promise.all
  var [a, b] = await Promise.all([
    new Promise(r => setTimeout(() => r('A'), 20)),
    new Promise(r => setTimeout(() => r('B'), 40)),
  ]);
  console.log('Promise.all:', a, b);

  // 4) Microtasks
  await Promise.resolve();
  console.log('microtasks done');
  console.log('total:', (performance.now() - t0).toFixed(0) + 'ms');
})();
