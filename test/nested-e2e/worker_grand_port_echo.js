/* Nested MessagePort e2e: grandchild worker. Takes the port re-transferred from its parent, listens and echoes back. */
onmessage = function (e) {
  var p = e.ports && e.ports[0];
  if (!p) { postMessage({ err: 'no port in event.ports' }); return; }
  p.onmessage = function (e2) { p.postMessage('echo:' + e2.data); };
  postMessage('reforwarded');
};
