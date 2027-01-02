#!/bin/bash
# Strict-mode network allowlist across the ISOLATED CLI + Worker boundary:
#   - strict without QZ_STRICT_NET denies fetch, WebSocket (tcpConnect) and
#     serve() (tcpListen); a failed listen must not leave serve() stuck
#   - QZ_STRICT_NET=host:port allows listed targets (fetch + serve listener),
#     still denies unlisted ports/URLs, and the allowlist reaches Workers.
# Usage: test_strict_network_e2e.sh <path-to-qzjs>
set -u
AM=${1:-./build_rt/qzjs}
AM="$(cd "$(dirname "$AM")" && pwd)/$(basename "$AM")"
WORK="$(mktemp -d)"
SERVER_PID=""
cleanup() {
    [ -n "$SERVER_PID" ] && kill "$SERVER_PID" 2>/dev/null
    rm -rf "$WORK"
}
trap cleanup EXIT

[ -x "$AM" ] || { echo "FAIL: qzjs binary not found at '$AM'"; exit 1; }
SB="$WORK/sb"
mkdir -p "$SB"

read -r PORT SRVPORT < <(python3 - <<'PY'
import socket
socks = []
for _ in range(2):
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    socks.append(s)
print(socks[0].getsockname()[1], socks[1].getsockname()[1])
PY
)
BADPORT=$((PORT + 1000))
while [ "$BADPORT" -gt 65535 ] || [ "$BADPORT" -eq "$PORT" ] || [ "$BADPORT" -eq "$SRVPORT" ]; do
    BADPORT=$((BADPORT - 1))
done

python3 - "$PORT" "$WORK/ready" <<'PY' &
import http.server, pathlib, sys
port = int(sys.argv[1])
ready = sys.argv[2]
class H(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = b"hello"
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        try:
            self.wfile.write(body)
        except BrokenPipeError:
            pass
    def log_message(self, *a):
        pass
class S(http.server.HTTPServer):
    def handle_error(self, request, client_address):
        pass
srv = S(("127.0.0.1", port), H)
pathlib.Path(ready).write_text("1")
srv.serve_forever()
PY
SERVER_PID=$!
for _ in $(seq 1 100); do [ -s "$WORK/ready" ] && break; sleep 0.05; done
if [ ! -s "$WORK/ready" ]; then
    echo "FAIL: local http server did not start"
    exit 1
fi

# ── 1. Deny by default (no net allowlist) ──
cat > "$WORK/deny_main.js" <<EOF
var out = { fetch: 'pending', ws: 'pending', serve: 'pending', serve2: 'pending' };
try { new WebSocket('ws://127.0.0.1:$PORT/'); out.ws = 'allowed'; }
catch (e) { out.ws = (e && e.name) + ':' + (String(e && e.message).indexOf('strict net_allowlist') >= 0); }
try { serve({ port: $SRVPORT, hostname: '127.0.0.1' }, function() { return new Response('x'); }); out.serve = 'allowed'; }
catch (e) { out.serve = (e && e.name) + ':' + (String(e && e.message).indexOf('strict net_allowlist') >= 0); }
try { serve({ port: $SRVPORT, hostname: '127.0.0.1' }, function() { return new Response('x'); }); out.serve2 = 'allowed'; }
catch (e) { out.serve2 = String(e && e.message).indexOf('strict net_allowlist') >= 0 ? 'denied' : String(e && e.message); }
fetch('http://127.0.0.1:$PORT/').then(
  function() { out.fetch = 'allowed'; },
  function(e) { out.fetch = (e && e.name) + ':' + (String(e && e.message).indexOf('strict net_allowlist') >= 0); }
).then(function() { console.log('DENY:' + JSON.stringify(out)); });
EOF
OUT="$(timeout 20 "$AM" --strict-sandbox="$SB" "$WORK/deny_main.js" 2>&1)"
RC=$?
echo "$OUT"
if [ "$RC" -ne 0 ] \
   || ! echo "$OUT" | grep -Fq '"fetch":"TypeError:true"' \
   || ! echo "$OUT" | grep -Fq '"ws":"TypeError:true"' \
   || ! echo "$OUT" | grep -Fq '"serve":"TypeError:true"' \
   || ! echo "$OUT" | grep -Fq '"serve2":"denied"'; then
    echo "FAIL: strict default-deny network checks (rc=$RC)"
    exit 1
fi

# ── 2. Allowlisted target works; unlisted port still denied ──
ALLOW_NET="127.0.0.1:$PORT,127.0.0.1:$SRVPORT"
cat > "$WORK/allow_main.js" <<EOF
var out = { serve: 'pending', fetch: 'pending', ws: 'pending', denied: 'pending' };
try {
  var srv = serve({ port: $SRVPORT, hostname: '127.0.0.1' }, function() { return new Response('x'); });
  out.serve = 'allowed';
  srv.close();
} catch (e) { out.serve = 'err:' + (e && e.message); }
try {
  var w = new WebSocket('ws://127.0.0.1:$PORT/');
  w.onerror = function() {};
  w.onclose = function() {};
  out.ws = 'allowed';
  setTimeout(function() { try { w.close(); } catch (e) {} }, 100);
} catch (e) { out.ws = 'err:' + (e && e.message); }
var p1 = fetch('http://127.0.0.1:$PORT/').then(function(r) { return r.text(); }).then(
  function(t) { out.fetch = 'ok:' + t; },
  function(e) { out.fetch = 'err:' + (e && e.message); });
var p2 = fetch('http://127.0.0.1:$BADPORT/').then(
  function() { out.denied = 'allowed'; },
  function(e) { out.denied = (e && e.name) + ':' + (String(e && e.message).indexOf('strict net_allowlist') >= 0); });
Promise.all([p1, p2]).then(function() { console.log('ALLOW:' + JSON.stringify(out)); });
EOF
OUT="$(QZ_STRICT_NET="$ALLOW_NET" timeout 20 "$AM" --strict-sandbox="$SB" "$WORK/allow_main.js" 2>&1)"
RC=$?
echo "$OUT"
if [ "$RC" -ne 0 ] \
   || ! echo "$OUT" | grep -Fq '"serve":"allowed"' \
   || ! echo "$OUT" | grep -Fq '"ws":"allowed"' \
   || ! echo "$OUT" | grep -Fq '"fetch":"ok:hello"' \
   || ! echo "$OUT" | grep -Fq '"denied":"TypeError:true"'; then
    echo "FAIL: strict allowlist network checks (rc=$RC)"
    exit 1
fi

# ── 3. Worker inherits the strict net allowlist ──
cat > "$SB/worker_net.js" <<EOF
self.onmessage = function() {
  var out = { fetch: 'pending', denied: 'pending' };
  var p1 = fetch('http://127.0.0.1:$PORT/').then(function(r) { return r.text(); }).then(
    function(t) { out.fetch = 'ok:' + t; },
    function(e) { out.fetch = 'err:' + (e && e.message); });
  var p2 = fetch('http://127.0.0.1:$BADPORT/').then(
    function() { out.denied = 'allowed'; },
    function(e) { out.denied = (e && e.name) + ':' + (String(e && e.message).indexOf('strict net_allowlist') >= 0); });
  Promise.all([p1, p2]).then(function() { postMessage(out); close(); });
};
EOF
cat > "$WORK/worker_main.js" <<EOF
var w = new Worker('file://$SB/worker_net.js');
var t = setTimeout(function() { console.log('WORKER_TIMEOUT'); }, 3000);
w.onmessage = function(e) { clearTimeout(t); console.log('WORKER:' + JSON.stringify(e.data)); };
w.onerror = function(e) { clearTimeout(t); console.log('WORKERERR:' + (e && e.message)); };
w.postMessage('go');
EOF
OUT="$(QZ_STRICT_NET="$ALLOW_NET" timeout 20 "$AM" --strict-sandbox="$SB" "$WORK/worker_main.js" 2>&1)"
RC=$?
echo "$OUT"
if [ "$RC" -ne 0 ] \
   || ! echo "$OUT" | grep -Fq '"fetch":"ok:hello"' \
   || ! echo "$OUT" | grep -Fq '"denied":"TypeError:true"'; then
    echo "FAIL: strict worker net allowlist inheritance (rc=$RC)"
    exit 1
fi

echo "PASS: strict network allowlist enforced across CLI + Worker"
exit 0
