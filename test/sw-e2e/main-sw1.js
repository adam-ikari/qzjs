/* SW-1 e2e - three fetch interception scenarios: 1) SW synthesizes a response 2) fetch inside the SW passes
 * through (reentrancy guard + real network round trip to serve()) 3) no respondWith falls back to the network.
 * keepalive interval required: after CLI eval returns, wait_idle needs an active
 * handle on the loop, otherwise a pure promise chain is judged idle and torn down early (same as SW-0 main.js). */
var SW_URL = 'file://__SW_DIR__/sw-sw1.js';
var PORT = 18431;
var keepalive = setInterval(function () {}, 50);

var server = serve({ port: PORT, hostname: '127.0.0.1' }, function (req) {
  return new Response('served:' + req.url.split('/').pop(), {
    status: 200,
    headers: { 'x-served': 'yes' },
  });
});

navigator.serviceWorker.register(SW_URL).then(function () {
  return navigator.serviceWorker.ready;
}).then(function () {
  var base = 'http://127.0.0.1:' + PORT;

  /* 1) intercept: SW synthesizes 201 + custom header + body */
  return fetch(base + '/sw-intercept').then(function (res) {
    return res.text().then(function (body) {
      console.log('p1: ' + res.status + ' ' + res.headers.get('x-sw') + ' ' + body);
    });
  }).then(function () {
    /* 2) fetch(event.request) inside the SW passes through -> real serve() response
     * (recursive interception would loop forever/time out, failing outright) */
    return fetch(base + '/sw-passthrough').then(function (res) {
      return res.text().then(function (body) {
        console.log('p2: ' + res.status + ' ' + res.headers.get('x-served') + ' ' + body);
      });
    });
  }).then(function () {
    /* 3) SW does not respondWith -> main thread falls back to the network */
    return fetch(base + '/sw-plain').then(function (res) {
      return res.text().then(function (body) {
        console.log('p3: ' + res.status + ' ' + body);
      });
    });
  });
}).then(function () {
  console.log('DONE');
  clearInterval(keepalive);
}).catch(function (e) {
  console.log('FAIL: ' + (e && e.message));
  clearInterval(keepalive);
});
