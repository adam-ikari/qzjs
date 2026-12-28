#!/bin/bash
# Strict mode across the ISOLATED process-worker boundary: a Worker spawned from
# a strict runtime is a separate qzjs-rt process and must receive the strict
# config (--strict/--fs-allow). Allowed paths stay readable; outside is denied.
# Usage: test_strict_worker_e2e.sh <path-to-qzjs>
set -u
AM=${1:-./build_rt/qzjs}
AM="$(cd "$(dirname "$AM")" && pwd)/$(basename "$AM")"
WORK="$(mktemp -d)"
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT

[ -x "$AM" ] || { echo "FAIL: qzjs binary not found at '$AM'"; exit 1; }
mkdir -p "$WORK/sb"
printf 'INSIDE\n' > "$WORK/sb/inside.txt"
printf 'SECRET\n' > "$WORK/outside.txt"
cat > "$WORK/sb/worker.js" <<EOF
self.onmessage = function() {
  var out = {};
  try { out.inside = qzjs.fs.readFileSync('$WORK/sb/inside.txt'); } catch (e) { out.inside = 'ERR:' + e.name; }
  try { out.outside = qzjs.fs.readFileSync('$WORK/outside.txt'); } catch (e) { out.outside = 'ERR:' + e.name; }
  postMessage(out);
  close();
};
EOF
cat > "$WORK/main.js" <<EOF
var w = new Worker('file://$WORK/sb/worker.js');
w.onmessage = function(e) { console.log('RESULT:' + JSON.stringify(e.data)); };
w.onerror = function(e) { console.log('WORKERERR:' + (e && e.message)); };
w.postMessage('go');
EOF

OUT="$(timeout 20 "$AM" --strict-sandbox="$WORK/sb" "$WORK/main.js" 2>&1)"
RC=$?
echo "$OUT"
if echo "$OUT" | grep -Fq 'RESULT:' \
   && echo "$OUT" | grep -Fq '"inside":"INSIDE\n"' \
   && echo "$OUT" | grep -Fq '"outside":"ERR:TypeError"'; then
    echo "PASS: strict worker allowed inside, denied outside"
    exit 0
fi
echo "FAIL: rc=$RC (expected strict worker to read inside and deny outside)"
exit 1
