#!/bin/bash
# SW-2 e2e - Cache API integration: install pre-cache (addAll) hit / miss goes
# to network and back-fills with put / cached hit after back-fill (serve count
# unchanged) / passthrough request proves the count.
# Expected output is matched line by line. Usage: bash test/service_worker_sw2_e2e.sh <path-to-qzjs>
set -u
AM="${1:-./build_grpc2/qzjs}"
DIR="$(cd "$(dirname "$0")/sw-e2e" && pwd)"

TMP="$(mktemp /tmp/qzjs-sw2.XXXXXX.js)" || exit 1
trap 'rm -f "$TMP"' EXIT
sed "s|__SW_DIR__|$DIR|g" "$DIR/main-sw2.js" > "$TMP"
OUT="$(timeout 20 "$AM" "$TMP" 2>&1)"
EXPECTED='SW2 install
SW2 activate
p1: 200 served:1
p2: 200 served:2
p3: 200 served:2
p4: 200 served:3
DONE'

if [ "$OUT" = "$EXPECTED" ]; then
  echo "PASS: service worker SW-2 e2e — pre-cache / fill / cache-hit / network-count"
  exit 0
fi
echo "FAIL: service worker SW-2 e2e output mismatch"
diff <(echo "$EXPECTED") <(echo "$OUT")
exit 1
