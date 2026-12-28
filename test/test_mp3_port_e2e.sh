#!/bin/bash
# M-P3 cross-process MessagePort e2e (§11 M-P3 verification gate / §8.2 peerEndpoint routing)
# Real process path (QZ_WORKER_BACKEND=process, default ISOLATED build):
#   1. mainRT<->worker process port round-trip -- one end in mainRT, one in the worker
#      process, bidirectional after transfer; with PID evidence (host/mainRT/worker
#      are three distinct processes, not inferred)
#   2. sibling relay: ch.port1->w1, ch.port2->w2, messages routed by mainRT (their LCA)
#      from the frame's dest endpoint to w2 -- §8.2 routing table semantics
#   3. crash cleanup: SIGKILL the worker process -> the peer port on mainRT side gets
#      one error; postMessage after death is silently ignored; mainRT survives and can
#      spawn a new worker + new port and complete a round-trip (no stale route hits
#      the new process)
# Usage: bash test/test_mp3_port_e2e.sh <path-to-qzjs>
set -u
AM="${1:-./build/qzjs}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
export QZ_WORKER_BACKEND=process

FIX="$(mktemp -d)"
OUT=""
HOSTPID=""
cleanup() {
  [ -n "$HOSTPID" ] && kill -9 "$HOSTPID" 2>/dev/null
  rm -rf "$FIX"
}
trap cleanup EXIT

[ -x "$AM" ] || { echo "FAIL: qzjs binary not found at '$AM'"; exit 1; }
fail() { echo "FAIL: $1"; [ -n "${2:-}" ] && { echo "--- got:"; printf '%s\n' "$2"; }; exit 1; }

# Process-backend availability probe: under a THREAD build processSpawn errors
# explicitly (no silent fallback), so this e2e only makes sense for ISOLATED builds
# -> skip rather than fail.
cat > "$FIX/probe.js" <<EOF
try { new Worker('file://$ROOT/test/worker_echo.js'); console.log('PROC-OK'); }
catch (e) { console.log('PROC-ERR:' + e.message); }
EOF
PROBE="$(timeout 15 "$AM" "$FIX/probe.js" 2>&1)"
case "$PROBE" in
  *PROC-OK*) ;;
  *) echo "SKIP: build has no process backend — $PROBE"; exit 0;;
esac

# -- Phase 2: sibling relay (the two port ends live in two worker processes, forwarded by mainRT) --
cat > "$FIX/p2.js" <<EOF
var keep = setInterval(function () {}, 50);
var ch = new MessageChannel();
var w1 = new Worker('file://$ROOT/test/worker_port_sibling_send.js');
var w2 = new Worker('file://$ROOT/test/worker_port_sibling_recv.js');
w2.onmessage = function (e) {
  console.log('relay:' + e.data);
  if (String(e.data).indexOf('recv:sib-hello') === 0) {
    console.log('P2-DONE');
    w1.terminate(); w2.terminate();
    clearInterval(keep);
  }
};
w2.postMessage('init', [ch.port2]);
w1.postMessage('init', [ch.port1]);
EOF
OUT="$(timeout 30 "$AM" "$FIX/p2.js" 2>&1)" || fail "phase 2 exit" "$OUT"
printf '%s\n' "$OUT" | grep -q "P2-DONE" || fail "2 sibling relay across processes" "$OUT"

# -- Phase 1 + 3: round-trip + PID evidence + crash cleanup --
cat > "$FIX/p13.js" <<EOF
var keep = setInterval(function () {}, 50);
var ch = new MessageChannel();
ch.port2.onmessage = function (e) {
  console.log('port2:' + e.data);
  if (e.data === 'ready') ch.port2.postMessage('ping');
  if (String(e.data).indexOf('echo:') === 0) console.log('RT-DONE');
};
ch.port2.addEventListener('error', function (e) {
  console.log('port2-error:' + (e && e.message));
  try { ch.port2.postMessage('after-death'); console.log('post-after-death:silent'); }
  catch (ex) { console.log('post-after-death:throw'); }
  /* fresh port + worker after death: proves the routing table was cleaned and no stale entry is hit */
  var w2 = new Worker('file://$ROOT/test/worker_port.js');
  var ch2 = new MessageChannel();
  ch2.port2.onmessage = function (e2) {
    console.log('after:' + e2.data);
    if (e2.data === 'ready') ch2.port2.postMessage('ping');
    if (String(e2.data).indexOf('echo:') === 0) { console.log('AFTER-DONE'); clearInterval(keep); }
  };
  w2.postMessage('init', [ch2.port1]);
});
var w = new Worker('file://$ROOT/test/worker_port.js');
w.postMessage('init', [ch.port1]);
console.log('READY');
EOF

# No timeout wrapper: $HOSTPID must be qzjs itself, otherwise pgrep -P finds timeout's child.
"$AM" "$FIX/p13.js" > "$FIX/p13.out" 2>&1 &
HOSTPID=$!

for _ in $(seq 1 100); do
  grep -q "RT-DONE" "$FIX/p13.out" 2>/dev/null && break
  kill -0 "$HOSTPID" 2>/dev/null || break
  sleep 0.1
done
OUT="$(cat "$FIX/p13.out" 2>/dev/null)"
printf '%s\n' "$OUT" | grep -q "port2:ready" || fail "1 port transfer to worker process" "$OUT"
printf '%s\n' "$OUT" | grep -q "port2:echo:ping" || fail "1 port round-trip mainRT<->worker" "$OUT"

# PID evidence: host -> mainRT (--qzjs-rt-server) -> worker process, all three distinct
MAINPID="$(pgrep -P "$HOSTPID" -f 'qzjs-rt' 2>/dev/null | head -1)"
WKPID=""
[ -n "$MAINPID" ] && WKPID="$(pgrep -P "$MAINPID" 2>/dev/null | head -1)"
[ -n "$MAINPID" ] || fail "PID evidence: no mainRT child of host $HOSTPID" "$OUT"
[ -n "$WKPID" ] || fail "PID evidence: no worker child of mainRT $MAINPID" "$OUT"
[ "$MAINPID" != "$WKPID" ] && [ "$MAINPID" != "$HOSTPID" ] \
  || fail "PID evidence: not three distinct processes" "host=$HOSTPID main=$MAINPID worker=$WKPID"

# Crash cleanup: hard-kill the worker process (not a graceful terminate) -> mainRT
# notices via fd EOF and cleans the table
kill -9 "$WKPID" 2>/dev/null || fail "kill -9 worker pid $WKPID failed" "$OUT"
for _ in $(seq 1 150); do
  grep -q "AFTER-DONE" "$FIX/p13.out" 2>/dev/null && break
  kill -0 "$HOSTPID" 2>/dev/null || break
  sleep 0.1
done
OUT="$(cat "$FIX/p13.out" 2>/dev/null)"
printf '%s\n' "$OUT" | grep -q "port2-error:" || fail "3 peer port error after worker crash" "$OUT"
printf '%s\n' "$OUT" | grep -q "post-after-death:silent" || fail "3 post after death must be silent" "$OUT"
printf '%s\n' "$OUT" | grep -q "after:echo:ping" || fail "3 no stale route: fresh port+worker works" "$OUT"

# mainRT/host completed a fresh round-trip even after the worker crash (after:echo:ping
# above is the evidence), then the script winds itself down -> wait for a clean exit
# (a crash would show up as a nonzero exit code).
wait "$HOSTPID" 2>/dev/null || fail "3 host exited abnormally after worker crash" "$OUT"
HOSTPID=""

echo "PASS: M-P3 cross-process MessagePort e2e — port round-trip (3 distinct PIDs) / sibling relay via LCA / crash cleanup + no stale"
