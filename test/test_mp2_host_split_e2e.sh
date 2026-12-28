#!/bin/bash
# M-P2 host <-> mainRT process split e2e (§11 M-P2 verification gate / §1.5 parity).
# Exercises the real two-process path against the qzjs CLI in an ISOLATED build:
#   1. eval round-trip: host qz_post_message → mainRT JS → message_cb → stdout
#   2. the split is real: while a script holds the runtime busy, a qzjs-rt child
#      exists under the host process (PID evidence, not inference)
#   3. clean exit: no leftover qzjs-rt child after a normal run
#   4. orphan reclamation (§6.4): SIGKILL the host → mainRT sees parent-fd EOF
#      → self-exits; no qzjs-rt process survives
#   5. worker-backend parity (§1.5): same worker script under THREAD and PROCESS
#      backends prints identical stdout
# Usage: bash test/test_mp2_host_split_e2e.sh <path-to-qzjs>
set -u
AM="${1:-./build/qzjs}"

DIR="$(cd "$(dirname "$0")" && pwd)"

# main-mp1.js worker URLs are repo-absolute paths (historical) -- CI's checkout is
# not at that path, so rewrite them to this repo root in a temp copy (the fixture
# itself is untouched).
ROOT="$(cd "$DIR/.." && pwd)"
FIX="$(mktemp -d)"
trap 'rm -rf "$FIX"' EXIT
sed "s#file:///home/gem/project/qzjs#file://$ROOT#g" "$DIR/mp1-e2e/main-mp1.js" \
  > "$FIX/main-mp1.js"
grep -q "file://$ROOT/test/mp1-e2e/" "$FIX/main-mp1.js" \
  || { echo "FAIL: fixture path rewrite"; exit 1; }

if [ ! -x "$AM" ]; then
  echo "FAIL: qzjs binary not found at '$AM'"
  exit 1
fi

fail() { echo "FAIL: $1"; [ -n "${2:-}" ] && { echo "--- got:"; printf '%s\n' "$2"; }; exit 1; }

# ── 1: eval round-trip (host → mainRT → host) ──
# setsid in the background so we get the process group id for the "no leftovers"
# check within the group; no machine-wide pgrep -f (a parallel e2e / unrelated
# qzjs-rt would cause false failures).
setsid timeout 20 "$AM" -e 'console.log("mp2:" + (1 + 1))' > "$FIX/mp2.out" 2>&1 &
P1=$!
wait "$P1"
OUT="$(cat "$FIX/mp2.out")"
[ "$OUT" = "mp2:2" ] || fail "1 eval round-trip mismatch" "$OUT"

# -- 3: no leftover child after a normal run (restricted to this group) --
if pgrep -g "$P1" -f "qzjs-rt" > /dev/null 2>&1; then
  fail "3 leftover qzjs-rt process after normal exit" "$(pgrep -g "$P1" -af qzjs-rt)"
fi

# ── 2 + 4: real two-process split + orphan reclamation ──
TMP="$(mktemp)"
# Note: no timeout wrapper here -- $HOST must be qzjs itself, otherwise pgrep -P
# finds timeout's child instead of mainRT (same in the mp1 e2e). Cleanup is the
# kill -9 below.
"$AM" -e 'console.log("READY"); setInterval(function () {}, 50);' \
  > "$TMP" 2>&1 &
HOST=$!
for _ in $(seq 1 100); do
  grep -q '^READY$' "$TMP" 2>/dev/null && break
  sleep 0.1
done
grep -q '^READY$' "$TMP" || { kill "$HOST" 2>/dev/null; cat "$TMP"; rm -f "$TMP"; fail "2 mainRT never became ready"; }
CHILD="$(pgrep -P "$HOST" -f qzjs-rt | head -1)"
[ -n "$CHILD" ] || { kill "$HOST" 2>/dev/null; rm -f "$TMP"; fail "2 no qzjs-rt child under host $HOST (no process split)"; }

kill -9 "$HOST"                       # host dies → mainRT must self-exit (EOF)
wait "$HOST" 2>/dev/null
ALIVE=1
for _ in $(seq 1 100); do
  kill -0 "$CHILD" 2>/dev/null || { ALIVE=0; break; }
  sleep 0.1
done
rm -f "$TMP"
[ "$ALIVE" = 0 ] || { kill -9 "$CHILD" 2>/dev/null; fail "4 mainRT $CHILD survived host SIGKILL (orphan leak)"; }

# ── 5: dual-backend JS parity (§1.5) — same script, both worker backends ──
A="$(QZ_WORKER_BACKEND=thread  timeout 30 "$AM" "$FIX/main-mp1.js" 2>&1)"
B="$(QZ_WORKER_BACKEND=process timeout 30 "$AM" "$FIX/main-mp1.js" 2>&1)"
[ -n "$A" ] || fail "5 thread-backend run produced no output"
[ "$A" = "$B" ] || fail "5 dual-backend parity mismatch" "$(printf 'thread:\n%s\nprocess:\n%s' "$A" "$B")"

echo "PASS: M-P2 host/mainRT split e2e — eval round-trip / real two-process / clean exit / orphan reclaim / dual-backend parity"
