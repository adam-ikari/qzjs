// M-P3 fixture (id collision regression): while creating its own MessageChannel, the worker also holds
// a port transferred from the parent. Two independent processes each allocate local ids from 1, so ids collide -- only the (owner,id) composite identity
// distinguishes them; a table keyed by id alone lets the self-made channel overwrite the transferred port entry (losing the echo).
onmessage = function (e) {
  var own = new MessageChannel();
  var ownGot = [];
  own.port2.onmessage = function (e2) { ownGot.push(String(e2.data)); };
  own.port1.postMessage('self');          // local channel self-test: both must work
  var p = e.ports && e.ports[0];
  if (!p) { postMessage({ err: 'no port in event.ports' }); return; }
  p.onmessage = function (e2) {
    p.postMessage('echo:' + e2.data + '|own=' + ownGot.join(','));
  };
  p.postMessage('ready');
};
