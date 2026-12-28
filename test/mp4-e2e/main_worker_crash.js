/* M-P4 fixture: worker crash -> main RT dispatches an error event (section 9.3); the main RT stays
 * alive and can spawn a new worker (no stale state). */
var keep = setInterval(function () {}, 50);
var w = new Worker('file://__ROOT__/test/mp4-e2e/worker_keepalive.js');
w.onerror = function (e) {
  console.log('ONERROR:' + (e && e.message));
  /* main RT still healthy after the crash: new worker round-trips fine */
  var w2 = new Worker('file://__ROOT__/test/mp4-e2e/worker_echo.js');
  w2.onmessage = function (e2) {
    console.log('after-crash:' + e2.data);
    if (String(e2.data).indexOf('echo:') === 0) {
      console.log('CRASH-DONE');
      clearInterval(keep);
    }
  };
  w2.postMessage('ping');
};
w.onmessage = function () { console.log('WORKER-READY'); };
