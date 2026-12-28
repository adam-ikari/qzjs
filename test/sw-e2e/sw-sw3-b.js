/* SW-3 e2e service worker - version B (after update): /who -> 'B'.
 * postMessage('B-activate') at the top of activate gives the main thread an explicit signal (I4);
 * waitUntil suspends until the main thread replies 'go', only then activate_done - the observation
 * window is signal-driven, not wall-clock, so CI load is irrelevant. */
self.addEventListener('install', function () {
  console.log('SW3-B install');
});
self.addEventListener('activate', function (event) {
  console.log('SW3-B activate');
  postMessage('B-activate');
  event.waitUntil(new Promise(function (resolve) {
    self.addEventListener('message', function onGo(ev) {
      if (ev.data === 'go') { self.removeEventListener('message', onGo); resolve(); }
    });
  }));
});
self.addEventListener('fetch', function (event) {
  if (event.request.url.indexOf('/who') !== -1) {
    event.respondWith(new Response('B', { status: 200 }));
  }
});
