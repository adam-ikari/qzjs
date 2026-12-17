#!/bin/bash
# Worker builtins dual-backend parity e2e (§1.5):
#   the same script runs once on the THREAD and once on the PROCESS backend; the
#   builtin results must be byte-identical. Web Storage is exercised on the PROCESS
#   run only -- THREAD workers do not mount it by design (local-storage.js §B/基线).
#
# Fills an MP2 parity gap: test/mp1-e2e/main-mp1.js only does one postMessage round-trip
# (a string), and the language builtins and web surface inside a worker were never compared
# across the two backends. Here the worker evaluates Map/Set/structuredClone/TextEncoder/
# queueMicrotask/Promise/JSON/Array builtins, and (PROCESS only) both localStorage domains
# (through the single-owner synchronous proxy), stringing the results back to the main
# thread to print. The PROCESS storage half is the K1 regression: the owner must have its
# storage dispatch materialized even if nothing in the main runtime touched Web Storage.
#
# Usage: bash test/test_worker_builtins_parity_e2e.sh <path-to-qzjs>
set -u
AM="${1:-./build/qzjs}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
FIX="$(mktemp -d)"
TMPLS="$(mktemp -d)"
trap 'rm -rf "$FIX" "$TMPLS"' EXIT

[ -x "$AM" ] || { echo "FAIL: qzjs binary not found at '$AM'"; exit 1; }
fail() { echo "FAIL: $1"; [ -n "${2:-}" ] && { echo "--- got:"; printf '%s\n' "$2"; }; exit 1; }

# Process-backend availability probe (under a THREAD build processSpawn errors explicitly, no silent fallback) -> skip
cat > "$FIX/probe.js" <<EOF
try { new Worker('file://$ROOT/test/worker_echo.js'); console.log('PROC-OK'); }
catch (e) { console.log('PROC-ERR:' + e.message); }
EOF
PROBE="$(QZ_WORKER_BACKEND=process timeout 15 "$AM" "$FIX/probe.js" 2>&1)"
case "$PROBE" in
  *PROC-OK*) ;;
  *) echo "SKIP: build has no process backend — $PROBE"; exit 0;;
esac

cat > "$FIX/w.js" <<'JS'
onmessage = function (e) {
  var out = [];
  var m = new Map([['a', 1], ['b', 2]]);
  out.push('map=' + JSON.stringify([m.size, m.get('a'), m.has('b'), [...m.keys()]]));
  var s = new Set([3, 1, 3, 2]);
  out.push('set=' + [...s].join(','));
  var o = structuredClone({ n: 1, arr: [1, { x: 'y' }], t: new Date(0).getTime() });
  out.push('clone=' + JSON.stringify(o));
  out.push('enc=' + new TextEncoder().encode('hé').length);
  out.push('json=' + JSON.stringify({ z: [1, null, 'q'], u: undefined }));
  out.push('arr=' + [3, 1, 2].sort().map(function (x) { return x * 2; }).join('-'));
  var order = [];
  Promise.resolve().then(function () { order.push('p'); });
  queueMicrotask(function () { order.push('m'); });
  if (e.data === 'storage') {
    localStorage.setItem('pk', 'pv');
    sessionStorage.setItem('sk', 'sv');
    out.push('ls=' + localStorage.getItem('pk') + ':' + localStorage.length);
    out.push('ss=' + sessionStorage.getItem('sk') + ':' + sessionStorage.length);
  }
  Promise.resolve().then(function () {
    out.push('micro=' + order.join(','));
    postMessage(out.join('|'));
  });
};
JS

cat > "$FIX/main.tpl" <<'JS'
var keep = setInterval(function () {}, 50);
var w = new Worker('file://__FIX__/w.js');
w.onmessage = function (e) {
  console.log(e.data);
  clearInterval(keep);
};
w.onerror = function (e) { console.log('worker-error:' + (e && e.message)); clearInterval(keep); };
w.postMessage('__PAYLOAD__');
JS

run() {  # run <backend> <payload: storage|plain>
    sed -e "s#__FIX__#$FIX#g" -e "s#__PAYLOAD__#$2#g" "$FIX/main.tpl" > "$FIX/main_$1.js"
    QZ_WORKER_BACKEND=$1 QZ_LOCALSTORAGE_FILE="$TMPLS/$1.json" \
        timeout 30 "$AM" "$FIX/main_$1.js" 2>&1
}

A="$(run thread plain)"; RCa=$?
B="$(run process storage)"; RCb=$?

[ "$RCa" = 0 ] || fail "thread backend exit $RCa" "$A"
[ "$RCb" = 0 ] || fail "process backend exit $RCb" "$B"
printf '%s\n' "$A" | grep -q '^map=' || fail "thread backend produced no worker output" "$A"
printf '%s\n' "$B" | grep -q '|ls=' || fail "process backend did not exercise Web Storage" "$B"
# Builtins parity: the process run's storage lines are extra by design; strip them.
B_NO_STORAGE="$(printf '%s\n' "$B" | sed -e 's/|ls=[^|]*//' -e 's/|ss=[^|]*//')"
[ "$A" = "$B_NO_STORAGE" ] || fail "dual-backend builtin parity mismatch" \
    "$(printf 'thread:\n%s\nprocess (storage stripped):\n%s' "$A" "$B_NO_STORAGE")"
echo "PASS: worker builtins parity e2e (thread vs process) — $A"
