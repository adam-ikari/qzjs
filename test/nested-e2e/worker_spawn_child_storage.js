/* Nested storage e2e: worker (child). Starts a grandchild worker; the grandchild's localStorage requests are
 * relayed up through this process to the main RT owner (section 10.2 nested extension of the single-owner proxy). */
var g = new Worker('file:///home/gem/project/qzjs/test/nested-e2e/worker_grand_storage.js');
g.onmessage = function (e) { self.postMessage('grand:' + e.data); };
onmessage = function () { g.postMessage('go'); };
