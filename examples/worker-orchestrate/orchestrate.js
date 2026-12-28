/* qzjs example: worker orchestration (real-thread parallel computation)
 *
 * Demonstrates parallel computation with several real-thread Web Workers from
 * a host script:
 *
 *   1. Parallel  — create 3 workers at once, each on its own thread without blocking the others
 *   2. Dispatch  — each worker gets one prime-counting task (different ranges)
 *   3. Aggregate — once all workers reply, the parent thread summarizes and prints
 *
 * Run (repository root; the worker script path is resolved against cwd):
 *   ./build/qzjs examples/worker-orchestrate/orchestrate.js
 *
 * Required capabilities (built into qzjs):
 *   new Worker('file://...')   — real-thread worker (only file:// is supported)
 *   w.postMessage / w.onmessage — two-way messages (structured cloning)
 *   w.terminate()              — explicitly reclaim the worker thread
 *
 * Note: the qzjs CLI exits the process when there is no pending async work
 * (libuv handles) (wait_idle semantics), so the example keeps the event loop
 * alive with a guard setTimeout until all workers have replied.
 */

var WORKER_URL = 'file://examples/worker-orchestrate/task-worker.js';
var workers = [];          /* all live workers, reclaimed together after aggregation */
var results = [];          /* reply for each task (by dispatch index) */
var pending;               /* number of tasks not yet replied */

/* Three parallel tasks: count primes in [lo, hi] (sieve of Eratosthenes on the worker side) */
var tasks = [
  { type: 'countPrimes', lo: 2,      hi: 50000 },
  { type: 'countPrimes', lo: 50001,  hi: 100000 },
  { type: 'countPrimes', lo: 100001, hi: 150000 },
];
function aggregate() {
  clearTimeout(guardTimer);          /* aggregation done, remove the guard timer */
  var total = 0;
  for (var i = 0; i < results.length; i++) {
    var r = results[i];
    console.log('[host] worker#' + (i + 1) + '  [' + r.lo + ', ' + r.hi + '] -> ' +
                r.count + ' primes');
    total += r.count;
  }
  console.log('[host] aggregate: ' + total + ' primes in 2..150000');
  for (var j = 0; j < workers.length; j++) workers[j].terminate();
}

console.log('[host] dispatching ' + tasks.length + ' tasks in parallel to separate workers...');

/* One worker per task: record each reply, the last reply triggers aggregation */
tasks.forEach(function (task, idx) {
  var w = new Worker(WORKER_URL);
  workers.push(w);
  w.onmessage = function (e) {
    if (e.data.type === 'error') {
      console.log('[host] worker#' + (idx + 1) + ' error: ' + e.data.error);
      return;
    }
    results[idx] = e.data;
    if (--pending === 0) aggregate();
  };
  w.onerror = function (err) {
    console.log('[host] worker#' + (idx + 1) + ' exception: ' + err.message);
  };
  w.postMessage(task);
});
pending = tasks.length;

/* Guard timer: keeps the event loop alive while waiting for worker replies;
 * on timeout it reports and exits. aggregate() clears it once done, and the
 * process then exits normally. */
var guardTimer = setTimeout(function () {
  if (pending > 0) {
    console.log('[host] timeout: ' + pending + ' tasks without a reply');
  }
  for (var i = 0; i < workers.length; i++) workers[i].terminate();
}, 10000);
