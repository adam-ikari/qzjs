/* SW-0 e2e - 4 scenarios in order: 1) register->activated 2) install->activate order
 * 3) postMessage round trip 4) re-register same URL (SW-3: bytes unchanged -> no install, no replacement).
 * keepalive interval required: after CLI eval returns, wait_idle needs an active
 * handle on the loop, otherwise a pure promise chain is judged idle and torn down early. */
var SW_URL = 'file://__SW_DIR__/sw.js';
var keepalive = setInterval(function () {}, 50);
var ccCount = 0;
navigator.serviceWorker.addEventListener('controllerchange', function () {
  ccCount++;
});

navigator.serviceWorker.register(SW_URL).then(function () {
  return navigator.serviceWorker.ready;
}).then(function (reg) {
  var c = navigator.serviceWorker.controller;
  console.log('p1: state=' + c.state + ' scope=' + reg.scope);
  return new Promise(function (resolve) {
    c.onmessage = function (ev) {
      console.log('p3: ' + ev.data);
      resolve();
    };
    c.postMessage('ping');
  });
}).then(function () {
  var first = navigator.serviceWorker.controller;
  return navigator.serviceWorker.register(SW_URL).then(function () {
    var cur = navigator.serviceWorker.controller;
    console.log('p4: old=' + first.state + ' new=' + (cur ? cur.state : 'null') + ' cc=' + ccCount);
    console.log('DONE');
    clearInterval(keepalive);
  });
}).catch(function (e) {
  console.log('FAIL: ' + (e && e.message));
  clearInterval(keepalive);
});
