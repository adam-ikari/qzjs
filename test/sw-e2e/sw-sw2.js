/* SW-2 e2e service worker - Cache API integration:
 * install -> addAll pre-cache; fetch -> cache-first (hit returns cache, miss passes through
 * to the network and puts back the response, replying only after put settles - no backfill race).
 * /net-count is passed through to the network, proving the other requests really did not hit it. */
var BASE = 'http://127.0.0.1:18432';

self.addEventListener('install', function (event) {
  console.log('SW2 install');
  event.waitUntil(
    caches.open('v1').then(function (cache) {
      return cache.addAll([BASE + '/pre-cached']);
    })
  );
});

self.addEventListener('activate', function () {
  console.log('SW2 activate');
});

self.addEventListener('fetch', function (event) {
  var url = event.request.url;
  if (url.indexOf('/net-count') !== -1) {
    /* fallthrough: no respondWith -> main thread falls back to the network */
    return;
  }
  event.respondWith(
    caches.match(event.request).then(function (cached) {
      if (cached) return cached;
      return fetch(event.request).then(function (res) {
        var copy = res.clone(); /* SW-2: streaming tee clone */
        return caches.open('v1').then(function (cache) {
          return cache.put(event.request, copy);
        }).then(function () {
          return res; /* reply only after put settles */
        });
      });
    })
  );
});
