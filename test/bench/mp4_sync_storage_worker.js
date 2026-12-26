/* 4MB sync storage RPC benchmark: time the setItem round trip on the worker side and postMessage the result */
onmessage = function () {
  var size = (self.benchSize || 4 * 1024 * 1024);
  var s = 'x'.repeat(size);
  var t0 = Date.now();
  localStorage.setItem('bench', s);
  var t1 = Date.now();
  var chk = localStorage.getItem('bench');
  var t2 = Date.now();
  var v = localStorage.getItem('bench');
  var ok = v === s;
  localStorage.removeItem('bench');
  postMessage('set=' + (t1 - t0) + 'ms get=' + (t2 - t1) + 'ms ok=' + ok);
};