// M-P3 fixture: after receiving a MessagePort transferred from the parent, listen on it and relay the result to the parent process
// (gtest/e2e assert cross-process sibling relay success from this).
onmessage = function (e) {
  var p = e.ports && e.ports[0];
  if (!p) { postMessage({ err: 'no port in event.ports' }); return; }
  p.onmessage = function (e2) { postMessage('recv:' + e2.data); };
};
