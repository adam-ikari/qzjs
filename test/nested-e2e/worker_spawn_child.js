/* Nested spawn e2e: worker (child process) does new Worker inside its own process to start a grandchild
 * worker process, forwards messages from the parent to the grandchild, then sends the grandchild's replies
 * up to the parent. Proves worker processes can spawn (section 1.1 tree topology: any worker may spawn children). */
var WORKER_URL = 'file:///home/gem/project/qzjs/test/nested-e2e/worker_grand_echo.js';

var g = new Worker(WORKER_URL);
g.onmessage = function (ev) {
  self.postMessage('child-' + ev.data);
};
self.onmessage = function (ev) {
  g.postMessage(ev.data);
};
