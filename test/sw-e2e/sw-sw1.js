/* SW-1 e2e service worker - three fetch interception scenarios:
 * /sw-intercept   -> synthesized Response (respondWith)
 * /sw-passthrough -> fetch(event.request) passes through (fetch inside the SW is not
 *                    recursively intercepted; it goes over the real network to main-thread serve())
 * others          -> no respondWith -> main thread falls back to the network */
self.addEventListener('install', function () {
  console.log('SW1 install');
});
self.addEventListener('activate', function () {
  console.log('SW1 activate');
});
self.addEventListener('fetch', function (event) {
  var url = event.request.url;
  if (url.indexOf('/sw-intercept') !== -1) {
    event.respondWith(new Response('intercepted:' + event.request.method, {
      status: 201,
      statusText: 'Made Up',
      headers: { 'x-sw': '1' },
    }));
    return;
  }
  if (url.indexOf('/sw-passthrough') !== -1) {
    event.respondWith(fetch(event.request));
    return;
  }
  /* fallthrough: no respondWith -> network fallback */
});
