// M-P3 fixture: after receiving a MessagePort transferred from the parent, send one message through it.
// The peer may be in another worker process -- the message must be relayed by the main RT (LCA) according to the frame header dest endpoint.
onmessage = function (e) {
  var p = e.ports && e.ports[0];
  if (!p) { postMessage({ err: 'no port in event.ports' }); return; }
  p.postMessage('sib-hello');
};
