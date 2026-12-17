/* Nested MessagePort e2e: worker (child). Re-transfers the port received from the parent to the grandchild
 * (section 8.2 multi-hop transfer -> the child process registers a routing entry, and frames the peer still sends
 * to the old endpoint are re-targeted and forwarded). */
var g = new Worker('file:///home/gem/project/qzjs/test/nested-e2e/worker_grand_port_echo.js');
g.onmessage = function (e) {
  if (e.data === 'reforwarded') self.postMessage('reforwarded');
};
onmessage = function (e) {
  var p = e.ports && e.ports[0];
  if (!p) { self.postMessage({ err: 'relay: no port' }); return; }
  g.postMessage('take', [p]);
};
