/* SW-3 update-mechanism regression e2e - two scenarios pinned by review probes:
 * 1) revert-during-install (C1): A active -> install Bslow (install waitUntil suspends,
 *   postMessage('Bslow-install') explicit signal) -> write A bytes back to the file -> update() skips
 *   and resolves, the in-flight Bslow is superseded and cancelled, controller stays A, B never activates
 * 2) overlapping-activation (C2): A -> B (activate gated by signal) -> C, B is superseded by the
 *   C update mid-activation -> no orphan intermediate worker (both A and B redundant), final controller
 *   is the last version C (reference equality ===).
 * Script paths are passed in by the wrapper as arguments (arguments[0]=temp copy, arguments[1]=fixture directory).
 * keepalive interval required: after CLI eval returns, wait_idle needs an active handle on the loop. */
var SW_FILE = globalThis.arguments[0];
var SW_URL = 'file://' + SW_FILE;
var DIR = globalThis.arguments[1];
var A_FILE = DIR + '/sw-sw3-a.js';
var BSLOW_FILE = DIR + '/sw-sw3u-bslow.js';
var B_FILE = DIR + '/sw-sw3-b.js';
var C_FILE = DIR + '/sw-sw3u-c.js';
var keepalive = setInterval(function () {}, 50);
var ccCount = 0;
var reg = null;
var ctrlA = null;
var bsw = null;
var csw = null;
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

function copyFile(src) {
  return qzjs.fs.readFile(src).then(function (code) {
    return qzjs.fs.writeFile(SW_FILE, code);
  });
}

function sleep(ms) {
  return new Promise(function (resolve) { setTimeout(resolve, ms); });
}

function fetchWho() {
  return fetch('http://127.0.0.1:18433/who').then(function (res) {
    return res.text();
  });
}

/* -- scenario 0: concurrent register of the same URL (I2) - while the first install is unfinished, a second
 *   register (same bytes) must resolve to the same registration and must not reject the first caller.
 *   Old code: the second call did failSW('superseded') on the in-flight installing -> first promise rejected. -- */
var regA = navigator.serviceWorker.register(SW_URL);
var regB = navigator.serviceWorker.register(SW_URL);
Promise.all([regA, regB]).then(function (rs) {
  console.log('p0: same=' + (rs[0] === rs[1]));
  reg = rs[0];
  return navigator.serviceWorker.ready;
}).then(function () {
  ctrlA = navigator.serviceWorker.controller;
  console.log('p1: state=' + ctrlA.state + ' cc=' + ccCount);
  /* rewrite as Bslow -> slow install begins */
  return copyFile(BSLOW_FILE);
}).then(function () {
  var first = reg.update();
  bsw = reg.installing;
  first.then(function () {}, function () {});
  /* wait until Bslow install has started (explicit signal) -> roll back: write A bytes back */
  return waitMsg(bsw, 'Bslow-install').then(function () {
    return copyFile(A_FILE);
  }).then(function () {
    /* update() hits the rollback skip: in-flight Bslow is cancelled, active A is kept */
    return reg.update().then(function (r) {
      console.log('p2: skipResolve=' + (r === reg) +
        ' installingNull=' + (reg.installing === null) +
        ' ctrlA=' + (navigator.serviceWorker.controller === ctrlA));
      return fetchWho().then(function (body) {
        console.log('p3: during=' + body);
      });
    });
  });
}).then(function () {
  /* Bslow is cancelled: wait 1000ms (> Bslow's 500ms slow install) to confirm it never activated and
   * the controller is still A - under the old code Bslow would install_done->activate after 500ms and displace A */
  return sleep(1000).then(function () {
    var cur = navigator.serviceWorker.controller;
    return fetchWho().then(function (body) {
      console.log('p4: ctrlA=' + (cur === ctrlA) + ' during=' + body + ' cc=' + ccCount);
    });
  });
})
/* -- scenario 2: overlapping-activation -- */
.then(function () {
  /* version B (activate gated by signal): B waits for a main-thread signal after entering activating */
  return copyFile(B_FILE);
}).then(function () {
  var upd = reg.update();
  bsw = reg.installing;
  upd.then(function () {}, function () {});
  /* wait for B's top-of-activate signal -> B is activating (C2: still holds the _waiting slot) */
  return waitMsg(bsw, 'B-activate').then(function () {
    /* mid-activation of B -> switch to C and update -> B must be superseded (no orphan) */
    return copyFile(C_FILE);
  }).then(function () {
    var upd2 = reg.update();
    csw = reg.installing;
    upd2.then(function () {}, function () {});
    /* C finishes activate -> controller replaced by C (cc=2) */
    return waitCC(2).then(function () {
      var cur = navigator.serviceWorker.controller;
      return fetchWho().then(function (body) {
        console.log('p5: ctrlC=' + (cur === csw) + ' during=' + body +
          ' A=' + ctrlA.state + ' B=' + bsw.state + ' C=' + csw.state +
          ' waitNull=' + (reg.waiting === null) + ' instNull=' + (reg.installing === null));
        console.log('DONE');
        clearInterval(keepalive);
      });
    });
  });
}).catch(function (e) {
  console.log('FAIL: ' + (e && e.message));
  clearInterval(keepalive);
});
