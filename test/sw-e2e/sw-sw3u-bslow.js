/* SW-3 update-regression service worker - slow-install version B': postMessage('Bslow-install')
 * explicit signal at the top of install, then waitUntil suspends 500ms before install_done.
 * If the rollback update() did not cancel the in-flight install (C1 bug), that install_done 500ms later
 * would drive Bslow to activate and displace A; after the fix Bslow is superseded and terminated before
 * install_done and never activates. */
self.addEventListener('install', function (event) {
  console.log('SW3U-Bslow install');
  postMessage('Bslow-install');
  event.waitUntil(new Promise(function (resolve) { setTimeout(resolve, 500); }));
});
self.addEventListener('activate', function () {
  console.log('SW3U-Bslow activate');
});
self.addEventListener('fetch', function (event) {
  if (event.request.url.indexOf('/who') !== -1) {
    event.respondWith(new Response('B', { status: 200 }));
  }
});
