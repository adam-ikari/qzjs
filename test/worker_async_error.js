// A2 fixture: throws while running (in a timer callback). self.onerror catches the
// ErrorEvent dispatched by reportError and reports it to the parent; the worker then keeps processing messages (liveness check).
self.onerror = function (e) {
  postMessage({ workerErr: e.message });
};
onmessage = function (e) {
  if (e.data === 'boom-later') {
    setTimeout(function () { throw new Error('async-boom'); }, 10);
    postMessage('scheduled');
  } else {
    postMessage('alive:' + e.data);
  }
};
