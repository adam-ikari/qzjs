#!/bin/bash
# SW-3 update-mechanism regression e2e -- two scenarios pinned by review probes:
# (1) revert-during-install (C1): A active -> install Bslow (slow install) -> roll back to A's bytes
#   -> update() resolves as skipped, the in-flight B is cancelled, controller stays A, B never activates
# (2) overlapping-activation (C2): A->B (activate gated)->C, B is superseded mid-activation
#   -> no orphan intermediate worker (both A and B are redundant), and the final controller is the last version C
# The script copy lives in /tmp (mktemp) and is passed to main-sw3u.js as an argument (I3) -- zero pollution of the working tree.
# Expected output is matched line by line. Usage: bash test/service_worker_sw3_update_e2e.sh <path-to-qzjs>
set -u
AM="${1:-./build_grpc2/qzjs}"
DIR="$(cd "$(dirname "$0")/sw-e2e" && pwd)"
TMP="$(mktemp --suffix=.js /tmp/qzjs-sw3u-run-XXXXXX)"
trap 'rm -f "$TMP"' EXIT
cp "$DIR/sw-sw3-a.js" "$TMP"
OUT="$(timeout 20 "$AM" "$DIR/main-sw3u.js" "$TMP" "$DIR" 2>&1)"
EXPECTED='SW3-A install
p0: same=true
SW3-A activate
p1: state=activated cc=1
SW3U-Bslow install
p2: skipResolve=true installingNull=true ctrlA=true
p3: during=A
p4: ctrlA=true during=A cc=1
SW3-B install
SW3-B activate
SW3U-C install
SW3U-C activate
p5: ctrlC=true during=C A=redundant B=redundant C=activated waitNull=true instNull=true
DONE'

if [ "$OUT" = "$EXPECTED" ]; then
  echo "PASS: service worker SW-3 update regression — revert-during-install / overlapping-activation"
  exit 0
fi
echo "FAIL: service worker SW-3 update regression output mismatch"
diff <(echo "$EXPECTED") <(echo "$OUT")
exit 1
