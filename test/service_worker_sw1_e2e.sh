#!/bin/bash
# SW-1 e2e - three fetch interception scenarios: SW synthesized response
# (respondWith) / fetch inside SW passes through (re-entrancy guard + real
# network fallback serve()) / no respondWith falls back to network.
# Expected output is matched line by line. Usage: bash test/service_worker_sw1_e2e.sh <path-to-qzjs>
set -u
AM="${1:-./build_grpc2/qzjs}"
DIR="$(cd "$(dirname "$0")/sw-e2e" && pwd)"

TMP="$(mktemp /tmp/qzjs-sw1.XXXXXX.js)" || exit 1
trap 'rm -f "$TMP"' EXIT
sed "s|__SW_DIR__|$DIR|g" "$DIR/main-sw1.js" > "$TMP"
OUT="$(timeout 20 "$AM" "$TMP" 2>&1)"
EXPECTED='SW1 install
SW1 activate
p1: 201 1 intercepted:GET
p2: 200 yes served:sw-passthrough
p3: 200 served:sw-plain
DONE'

if [ "$OUT" = "$EXPECTED" ]; then
  echo "PASS: service worker SW-1 e2e — intercept / passthrough / network-fallback"
  exit 0
fi
echo "FAIL: service worker SW-1 e2e output mismatch"
diff <(echo "$EXPECTED") <(echo "$OUT")
exit 1
