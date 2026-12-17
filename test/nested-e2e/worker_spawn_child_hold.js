/* Nested spawn e2e: worker (child), starts a grandchild worker and stays alive - the middle layer of the death-cascade case. */
var g = new Worker('file:///home/gem/project/qzjs/test/nested-e2e/worker_grand_echo.js');
self.onmessage = function (e) { g.postMessage(e.data); };
setInterval(function () {}, 100);
