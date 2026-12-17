/* M-R2 multi-RT composition model e2e (PROCESS backend) - section 14.3 scenarios regressed on real process workers:
 *   - 2 contexts (qzContext.spawn) and 2 workers (process backend) coexist orthogonally
 *   - ctx suspend/resume interleaved with worker postMessage: send/receive still works while suspended, and after
 *     resume both axes give correct results (no deadlock: the script runs to the end; no message lost)
 *   - worker messages are still dispatched after ctx destroy
 *   - workers belong to the rt: they exit gracefully after terminate, no leftover child processes
 * Output contract (compared verbatim by test/test_mr2_composition_e2e.sh):
 *   echoes:6
 *   DONE
 * Any failed assertion -> FAIL:<reason> and DONE is not printed.
 */
var DIR = 'file:///home/gem/project/qzjs/test/mr2-e2e/';
var STATE = '/tmp/qzjs-mr2-state.bin';
var keepalive = setInterval(function () {}, 50);
var seen = Object.create(null);
var order = Object.create(null);   /* arrival order per worker (FIFO check) */
var failed = false;

function fail(msg) {
  if (failed) return;
  failed = true;
  console.log('FAIL:' + msg);
  clearInterval(keepalive);
  if (typeof w1 !== 'undefined') w1.terminate();
  if (typeof w2 !== 'undefined') w2.terminate();
}

function note(slot, data) {
  var k = slot + ':' + data;
  seen[k] = 1;
  (order[slot] = order[slot] || []).push(String(data));
}

var w1 = new Worker(DIR + 'worker_echo.js');
var w2 = new Worker(DIR + 'worker_echo.js');
w1.onmessage = function (e) { note('w1', e.data); };
w1.onerror = function (e) { fail('w1 error ' + JSON.stringify(e.data)); };
w2.onmessage = function (e) { note('w2', e.data); };
w2.onerror = function (e) { fail('w2 error ' + JSON.stringify(e.data)); };

var c1 = qzContext.spawn("globalThis.tag = 'c1';");
var c2 = qzContext.spawn("globalThis.tag = 'c2';");
if (c1 !== 1 || c2 !== 2) fail('spawn ids ' + c1 + ',' + c2);

/* Interleaving: worker messages interleaved with ctx suspend/resume/destroy (all in one synchronous section)
 *   a1/b1 - baseline: the two workers' message domains are independent
 *   a2 during suspend(c1) - suspending a ctx does not affect workers (send/receive as usual)
 *   b2 after resume(c1)    - resume does not change worker semantics
 *   a3/b3 after destroy(c2) - worker messages still dispatched after ctx destroy (section 14.3) */
w1.postMessage('a1');
w2.postMessage('b1');
qzContext.suspend(c1, STATE);
w1.postMessage('a2');
qzContext.resume(c1, '', STATE);
w2.postMessage('b2');
qzContext.destroy(c2);
w1.postMessage('a3');
w2.postMessage('b3');

var want = ['w1:a1', 'w2:b1', 'w1:a2', 'w2:b2', 'w1:a3', 'w2:b3'];
var wantOrder = {w1: ['a1', 'a2', 'a3'], w2: ['b1', 'b2', 'b3']};
var waited = 0;

var poll = setInterval(function () {
  waited += 100;
  var missing = [];
  for (var i = 0; i < want.length; i++) if (!seen[want[i]]) missing.push(want[i]);
  if (!missing.length) { finish(); return; }
  if (waited >= 10000) fail('missing ' + missing.join(','));
}, 100);

function finish() {
  clearInterval(poll);
  /* message FIFO within each worker: arrival order must equal postMessage order */
  var slots = ['w1', 'w2'];
  for (var s = 0; s < slots.length; s++) {
    var got = (order[slots[s]] || []).join(',');
    var exp = wantOrder[slots[s]].join(',');
    if (got !== exp) { fail(slots[s] + ' order ' + got + ' != ' + exp); return; }
  }
  console.log('echoes:' + want.length);
  w1.terminate();
  w2.terminate();
  setTimeout(function () {
    console.log('DONE');
    clearInterval(keepalive);
  }, 100);
}
