#!/bin/bash
# SW-0 e2e - one qzjs run covers 4 scenarios: activation state, install->activate
# order, postMessage round-trip, re-register same URL (SW-3: bytes unchanged ->
# no install, no replacement).
# Usage: bash test/service_worker_e2e.sh <path-to-qzjs>
set -u
AM="${1:-./build_grpc2/qzjs}"
DIR="$(cd "$(dirname "$0")/sw-e2e" && pwd)"

TMP="$(mktemp /tmp/qzjs-sw0.XXXXXX.js)" || exit 1
trap 'rm -f "$TMP"' EXIT
sed "s|__SW_DIR__|$DIR|g" "$DIR/main.js" > "$TMP"
OUT="$(timeout 20 "$AM" "$TMP" 2>&1)"
EXPECTED='SW install
SW activate
p1: state=activated scope=/
p3: echo:ping
p4: old=activated new=activated cc=1
DONE'

if [ "$OUT" = "$EXPECTED" ]; then
  echo "PASS: service worker e2e — activation / event order / roundtrip / same-url no-reinstall"
  exit 0
fi
echo "FAIL: service worker e2e output mismatch"
diff <(echo "$EXPECTED") <(echo "$OUT")
exit 1
