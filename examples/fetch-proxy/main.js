/* qzjs example: fetch outbound proxy (forward proxy)
 *
 * Demonstrates qzjs fetch()'s outbound proxy capability via the
 * HTTP(S)_PROXY / NO_PROXY environment variables (implemented transparently
 * in the C layer, the protocol is still JS — this example has not a line of C):
 *
 *   client process ──HTTP_PROXY──▶ forward proxy ──direct──▶ origin server
 *                                    ▲
 *                    qzjs fetch itself is also implemented in JS (serve + fetch),
 *                    the proxy is just a serve() handler that "parses the
 *                    absolute URL and forwards it"
 *
 *   Terminal 2 (client + local origin, with proxy env vars):
 *     HTTP_PROXY=http://127.0.0.1:18082 NO_PROXY=127.0.0.1,example.com \
 *       qzjs examples/fetch-proxy/main.js client
 *
 * The three behaviors demonstrated:
 *   1. NO_PROXY does not cover localhost  → request goes via the proxy (the
 *      proxy sees the absolute-form request line GET http://localhost:18081/hello,
 *      RFC 7230 §5.3.2), and the response carries an x-proxied-by header
 *      proving it went through the proxy
 *   2. NO_PROXY=127.0.0.1         → requests to 127.0.0.1 bypass the proxy and
 *      connect to the origin directly (response has no x-proxied-by header)
 *   3. NO_PROXY=…,example.com     → domain suffix match, external requests
 *      likewise connect directly (https through a proxy needs a CONNECT
 *      tunnel, which the minimal forward proxy does not implement; see README)
 *
 * Required capabilities (built into qzjs, no configuration needed):
 *   HTTP_PROXY / HTTPS_PROXY / NO_PROXY env vars  — fetch outbound proxy (C layer)
 *   serve({port}, handler)                       — HTTP listen + respond
 *   fetch / Response / URL                       — client and URL parsing
 *   globalThis.env / globalThis.arguments        — env and args injected by the CLI
 */

var PROXY_PORT = arguments[1] ? Number(arguments[1]) : 18082;
var ORIGIN_PORT = 18081;

if (arguments[0] === 'proxy') {
  /* ── proxy process: absolute URL → rewritten to a relative path, forwarded directly to the origin ── */
  serve({ port: PROXY_PORT, hostname: '127.0.0.1' }, async function (req) {
    var u = new URL(req.url);           // from the proxy's viewpoint this is an absolute URL
    var target = 'http://127.0.0.1:' + ORIGIN_PORT + u.pathname + u.search;
    console.log('[proxy] ' + req.method + ' ' + req.url + '  ->  ' + target);
    try {
      var up = await fetch(target);     // the proxy process has no HTTP_PROXY itself → direct connection
      var body = await up.arrayBuffer();
      var hdrs = { 'x-proxied-by': 'qzjs-fetch-proxy-example' };
      var ct = up.headers.get('content-type');
      if (ct) hdrs['Content-Type'] = ct;
      return new Response(body, { status: up.status, headers: hdrs });
    } catch (e) {
      return new Response('proxy upstream error: ' + e, { status: 502 });
    }
  });

} else {
  /* ── client + local origin process ── */

  /* origin: every path returns origin-hello */
  var srv = serve({ port: ORIGIN_PORT, hostname: '127.0.0.1' }, function (req) {
    console.log('[origin] ' + req.method + ' ' + req.url);
    return new Response('origin-hello', {
      status: 200,
      headers: { 'Content-Type': 'text/plain; charset=utf-8' },
    });
  });

  (async function () {
    /* 1) localhost is not in NO_PROXY → goes through the proxy */
    var r = await fetch('http://localhost:' + ORIGIN_PORT + '/hello');
    console.log('[client] via-proxy : status=' + r.status +
                '  x-proxied-by=' + r.headers.get('x-proxied-by') +
                '  body=' + (await r.text()));

    /* 2) 127.0.0.1 is excluded by NO_PROXY → direct, bypassing the proxy */
    var r2 = await fetch('http://127.0.0.1:' + ORIGIN_PORT + '/direct');
    console.log('[client] direct    : status=' + r2.status +
                '  x-proxied-by=' + r2.headers.get('x-proxied-by') +
                '  body=' + (await r2.text()));

    /* 3) example.com is excluded by the NO_PROXY suffix match → external
     *    direct connection (no proxy). Note: https through a proxy needs a
     *    CONNECT tunnel, and this minimal forward proxy only demonstrates
     *    plain-http forwarding; a real proxy (squid etc.) configured with
     *    HTTPS_PROXY does the tunneling. The external request here is also
     *    plain-http (https://example.com works too, just a bigger body). */
    try {
      var r3 = await fetch('http://example.com/');
      console.log('[client] internet  : status=' + r3.status +
                  '  len=' + (await r3.text()).length + '  (NO_PROXY direct)');
    } catch (e) {
      console.log('[client] internet  : unreachable (normal offline): ' + e);
    }
    srv.close();
    console.log('[client] done');
  })();
}
