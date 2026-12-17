/* Nested spawn e2e: main RT script, starts worker->grandchild and listens for the worker's error (section 9.3).
 * Used by the death-cascade case: when the worker is killed, the main RT must dispatch onerror and stay alive. */
var keep = setInterval(function () {}, 100);
var w = new Worker('file:///home/gem/project/qzjs/test/nested-e2e/worker_spawn_child_hold.js');
w.onerror = function (e) {
  console.log('MAINRT-ONERROR:' + (e && e.message));
};
console.log('READY');
