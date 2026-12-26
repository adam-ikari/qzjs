/* Nested spawn e2e: grandchild worker (child of the worker). Echoes with a prefix so levels are distinguishable. */
self.onmessage = function (ev) {
  self.postMessage('grand:' + ev.data);
};
