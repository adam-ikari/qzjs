/* M-P4 fixture: cross-process storage e2e (main RT owner + PROCESS worker proxy). */
var keep = setInterval(function () {}, 50);
localStorage.clear();
localStorage.setItem('k1', 'v1');
var w = new Worker('file://__ROOT__/test/mp4-e2e/worker_storage.js');
w.onmessage = function (e) {
  console.log('xproc:' + e.data);
  console.log('main-sees:' + localStorage.getItem('wkey'));
  console.log('main-len:' + localStorage.length);
  console.log('main-removed:' + localStorage.getItem('k1'));
  console.log('main-ss-sees:' + sessionStorage.getItem('skey'));      /* worker writes session -> main RT reads */
  console.log('main-ss-isolated:' + sessionStorage.getItem('wkey'));  /* localStorage key -> null */
  console.log('main-ls-isolated:' + localStorage.getItem('skey'));    /* session key -> null */
  console.log('STORAGE-DONE');
  clearInterval(keep);
};
w.postMessage('go');
