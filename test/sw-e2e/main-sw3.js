/* SW-3 e2e - three verification gates for the update mechanism:
 * 1) same URL, bytes unchanged -> update() does not trigger install, returns the same registration, controller unchanged
 * 2) script rewritten (bytes changed) -> update() goes install->activate->replaces the old SW
 * 3) while the new SW installs/activates, the old SW still intercepts fetch (no control vacuum)
 * The byte change is produced by rewriting the SW script file via qzjs.fs.writeFile; version B posts
 * 'B-activate' at the top of activate as an explicit signal to the main thread (I4), and waitUntil suspends
 * until the main thread replies 'go' - the observation window is signal-driven, not wall-clock, so CI load is irrelevant.
 * Script file paths are passed in by the wrapper as arguments (arguments[0]=temp copy, arguments[1]=fixture
 * directory): zero pollution of the working tree, parallel-safe (I3).
 * keepalive interval required: after CLI eval returns, wait_idle needs an active handle on the loop. */
var SW_FILE = globalThis.arguments[0];
var SW_URL = 'file://' + SW_FILE;
var SW_B_FILE = globalThis.arguments[1] + '/sw-sw3-b.js';
var keepalive = setInterval(function () {}, 50);
var ccCount = 0;
var ctrlA = null;
var bsw = null;
navigator.serviceWorker.addEventListener('controllerchange', function () {
  ccCount++;
});

function waitCC(target) {
  return new Promise(function (resolve) {
    if (ccCount >= target) { resolve(); return; }
    var poll = setInterval(function () {
      if (ccCount >= target) { clearInterval(poll); resolve(); }
    }, 10);
  });
}

function waitMsg(sw, data) {
  return new Promise(function (resolve) {
    sw.addEventListener('message', function onMsg(ev) {
      if (ev.data === data) { sw.removeEventListener('message', onMsg); resolve(); }
    });
  });
}

function fetchWho() {
  return fetch('http://127.0.0.1:18433/who').then(function (res) {
    return res.text();
  });
}

navigator.serviceWorker.register(SW_URL).then(function (reg1) {
  return navigator.serviceWorker.ready.then(function () { return reg1; });
}).then(function (reg1) {
  ctrlA = navigator.serviceWorker.controller;
  console.log('p1: state=' + ctrlA.state + ' cc=' + ccCount);
  /* gate 1: bytes unchanged -> update() does not install, same registration, controller unchanged */
  var before = navigator.serviceWorker.controller;
  return reg1.update().then(function (r2) {
    var after = navigator.serviceWorker.controller;
    console.log('p2: sameReg=' + (r2 === reg1) + ' sameCtrl=' + (before === after) + ' cc=' + ccCount);
    /* rewrite script -> bytes changed */
    return qzjs.fs.readFile(SW_B_FILE).then(function (code) {
      return qzjs.fs.writeFile(SW_FILE, code);
    }).then(function () {
      var upd = reg1.update();
      bsw = reg1.installing;
      upd.then(function () {}, function () {});
      /* gate 3 (I4 explicit signal): wait for B's top-of-activate signal -> B is activating,
       * old SW (A) is still controller; the observation window is signal-bounded, not wall-clock */
      return waitMsg(bsw, 'B-activate').then(function () {
        return fetchWho().then(function (body) {
          var cur = navigator.serviceWorker.controller;
          console.log('p3: during=' + body + ' ctrlA=' + (cur === ctrlA));
          bsw.postMessage('go');   /* let B finish activate */
        });
      });
    });
  });
}).then(function () {
  /* gate 2: wait for B to finish activation and replace -> new SW intercepts */
  return waitCC(2).then(function () {
    var c = navigator.serviceWorker.controller;
    return fetchWho().then(function (body) {
      console.log('p4: after=' + body + ' ctrlB=' + (c === bsw) + ' cc=' + ccCount);
      /* B is active: bytes unchanged -> update no longer installs */
      var before = navigator.serviceWorker.controller;
      return navigator.serviceWorker.getRegistration().then(function (reg) {
        return reg.update().then(function (r3) {
          var after = navigator.serviceWorker.controller;
          console.log('p5: sameReg=' + (r3 === reg) + ' sameCtrl=' + (before === after) + ' cc=' + ccCount);
          console.log('DONE');
          clearInterval(keepalive);
        });
      });
    });
  });
}).catch(function (e) {
  console.log('FAIL: ' + (e && e.message));
  clearInterval(keepalive);
});
