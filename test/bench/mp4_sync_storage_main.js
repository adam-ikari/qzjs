/* Main RT side: spawn a worker to run the sync storage benchmark and print the total time.
 * Note: the main RT must init storage first (otherwise the worker's first storage RPC hangs -- pre-existing
 * behavior, see the brain notes). */
var keep = setInterval(function () {}, 50);
localStorage.setItem('__bench_init', '1');
var w = new Worker('file://__ROOT__/test/bench/mp4_sync_storage_worker.js');
var t0 = Date.now();
w.onmessage = function (e) {
  console.log('wall=' + (Date.now() - t0) + 'ms ' + e.data);
  clearInterval(keep);
  w.terminate();
};
w.postMessage('go');