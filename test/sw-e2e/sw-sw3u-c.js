/* SW-3 update-regression service worker - version C (last version): /who -> 'C', install/activate complete immediately */
self.addEventListener('install', function () {
  console.log('SW3U-C install');
});
self.addEventListener('activate', function () {
  console.log('SW3U-C activate');
});
self.addEventListener('fetch', function (event) {
  if (event.request.url.indexOf('/who') !== -1) {
    event.respondWith(new Response('C', { status: 200 }));
  }
});
