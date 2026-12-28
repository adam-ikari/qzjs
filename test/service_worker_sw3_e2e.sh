#!/bin/bash
# SW-3 e2e - three update-mechanism gates: (1) same URL, unchanged bytes -> no
# install (2) bytes changed -> install->activate->replace (3) old SW still
# intercepts while the new SW installs (no control vacuum).
# The script copy lives in /tmp (mktemp) and is passed to main-sw3.js as an
# argument (I3) - zero pollution of the worktree, parallel-safe.
# Expected output is matched line by line. Usage: bash test/service_worker_sw3_e2e.sh <path-to-qzjs>
set -u
AM="${1:-./build_grpc2/qzjs}"
DIR="$(cd "$(dirname "$0")/sw-e2e" && pwd)"
TMP="$(mktemp --suffix=.js /tmp/qzjs-sw3-run-XXXXXX)"
trap 'rm -f "$TMP"' EXIT
cp "$DIR/sw-sw3-a.js" "$TMP"

OUT="$(timeout 20 "$AM" "$DIR/main-sw3.js" "$TMP" "$DIR" 2>&1)"
EXPECTED='SW3-A install
SW3-A activate
p1: state=activated cc=1
p2: sameReg=true sameCtrl=true cc=1
SW3-B install
SW3-B activate
p3: during=A ctrlA=true
p4: after=B ctrlB=true cc=2
p5: sameReg=true sameCtrl=true cc=2
DONE'

if [ "$OUT" = "$EXPECTED" ]; then
  echo "PASS: service worker SW-3 e2e — byte-compare skip / update-replace / no-control-vacuum"
  exit 0
fi
echo "FAIL: service worker SW-3 e2e output mismatch"
diff <(echo "$EXPECTED") <(echo "$OUT")
exit 1
