/* Nested MessagePort e2e: main RT. port2 stays local, port1 is transferred via the worker on to the grandchild;
 * messages main<->grandchild cross two levels (relay = worker, re-targeted forwarding), expecting G2M:echo:hello. */
var keep = setInterval(function () {}, 50);
var ch = new MessageChannel();
var w = new Worker('file:///home/gem/project/qzjs/test/nested-e2e/worker_port_relay.js');
ch.port2.onmessage = function (e) {
  console.log('G2M:' + e.data);
  if (String(e.data).indexOf('echo:') === 0) {
    console.log('DONE');
    w.terminate();
    clearInterval(keep);
  }
};
w.onmessage = function (e) {
  if (e.data === 'reforwarded') ch.port2.postMessage('hello');
};
w.postMessage('init', [ch.port1]);
