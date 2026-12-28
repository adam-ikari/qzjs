/* SW-2 e2e - four Cache integration scenarios: 1) install pre-cache hit 2) miss backfilled from network
 * 3) cache hit after backfill (serve counter unchanged) 4) a pass-through request proves the counter (3 really did not hit the network).
 * keepalive interval required: after CLI eval returns, wait_idle needs an active
 * handle on the loop, otherwise a pure promise chain is judged idle and torn down early (same as SW-0/1 main). */
var SW_URL = 'file://__SW_DIR__/sw-sw2.js';
var PORT = 18432;
var keepalive = setInterval(function () {}, 50);

var hits = 0;
var server = serve({ port: PORT, hostname: '127.0.0.1' }, function (req) {
  hits++;
  return new Response('served:' + hits, { status: 200 });
});

function p(label, url) {
  return fetch(url).then(function (res) {
    return res.text().then(function (body) {
      console.log(label + ': ' + res.status + ' ' + body);
    });
  });
}

navigator.serviceWorker.register(SW_URL).then(function () {
  return navigator.serviceWorker.ready;
}).then(function () {
  var base = 'http://127.0.0.1:' + PORT;
  return p('p1', base + '/pre-cached')
    .then(function () { return p('p2', base + '/cache-fill'); })
    .then(function () { return p('p3', base + '/cache-fill'); })
    .then(function () { return p('p4', base + '/net-count'); });
}).then(function () {
  console.log('DONE');
  clearInterval(keepalive);
}).catch(function (e) {
  console.log('FAIL: ' + (e && e.message));
  clearInterval(keepalive);
});
