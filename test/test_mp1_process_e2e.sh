#!/bin/bash
# M-P1 process-backend e2e (review I7) — exercises the real two-process path
# against the qzjs CLI (QZ_WORKER_BACKEND=process). Three phases:
#   1.  spawn → handshake → postMessage round-trip → graceful terminate (tier-1)
#   1b. >64KB payload round-trip — frame spans multiple pipe reads, so the
#       receiver must accumulate a partial frame (2018 regression guard: the
#       M-P4 frame-accumulator change dropped that check → heap corruption)
#   2.  hard SIGKILL the child mid-flight → parent survives (C2 MSG_NOSIGNAL)
#       → zombie reaped + slot released (I1) so a fresh Worker spawns → no
#       leftover temp script file (C1)
# Usage: bash test/test_mp1_process_e2e.sh <path-to-qzjs>
set -u
AM="${1:-./build_e2e/qzjs}"
DIR="$(cd "$(dirname "$0")/mp1-e2e" && pwd)"
export QZ_WORKER_BACKEND=process

# main-mp1*.js worker URLs are repo-absolute paths (historical) -- CI's checkout is
# not at that path, so rewrite them to this repo root in a temp copy (the fixture
# itself is untouched).
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
FIX="$(mktemp -d)"
trap 'rm -rf "$FIX"' EXIT
for f in main-mp1.js main-mp1-big.js main-mp1-kill.js; do
  sed "s#file:///home/gem/project/qzjs#file://$ROOT#g" "$DIR/$f" > "$FIX/$f"
  grep -q "file://$ROOT/test/mp1-e2e/" "$FIX/$f" || { echo "FAIL: fixture path rewrite"; exit 1; }
done

if [ ! -x "$AM" ]; then
  echo "FAIL: qzjs binary not found at '$AM'"
  exit 1
fi

# Contract lock: worker/mainRT startup source goes over a pipe (--script-stdin),
# never touching disk. Either prefix appearing means a regression (someone went
# back to writing temp files).
rm -f /tmp/qzjs-worker-* /tmp/qzjs-rt-script-*

# ── Phase 1: graceful round-trip + terminate ──
OUT1="$(timeout 20 "$AM" "$FIX/main-mp1.js" 2>&1)"
EXP1=$'echo:ping\nDONE'
if [ "$OUT1" != "$EXP1" ]; then
  echo "FAIL: phase 1 (graceful round-trip) output mismatch"
  diff <(printf '%s\n' "$EXP1") <(printf '%s\n' "$OUT1")
  exit 1
fi

# ── Phase 1b: >64KB payload round-trip (multi-read frame accumulation) ──
OUT1B="$(timeout 20 "$AM" "$FIX/main-mp1-big.js" 2>&1)"
EXP1B=$'big:131072:7:9\nDONE'
if [ "$OUT1B" != "$EXP1B" ]; then
  echo "FAIL: phase 1b (>64KB round-trip) output mismatch"
  diff <(printf '%s\n' "$EXP1B") <(printf '%s\n' "$OUT1B")
  exit 1
fi

# ── Phase 2: hard kill + respawn + no zombie / no temp leak ──
TMP="$(mktemp)"
setsid "$AM" "$FIX/main-mp1-kill.js" > "$TMP" 2>&1 &
PARENT=$!
# Wait for the worker to come up (READY) so the child exists to kill.
for i in $(seq 1 50); do
  grep -q '^READY$' "$TMP" 2>/dev/null && break
  sleep 0.1
done
# Locate the worker process by argv (`--qzjs-worker`) restricted to this test's
# process group (after setsid PGID=PARENT; mainRT and worker share the group, which
# holds only this test's qzjs-rt) -- no machine-wide pgrep -f that could hit a
# parallel e2e / unrelated qzjs-rt.
CHILD="$(pgrep -g "$PARENT" -f -- '--qzjs-worker' | head -1)"
if [ -z "$CHILD" ]; then
  echo "FAIL: phase 2 — no qzjs-rt child found under parent $PARENT"
  kill "$PARENT" 2>/dev/null
  wait "$PARENT" 2>/dev/null
  cat "$TMP"; rm -f "$TMP"
  exit 1
fi
kill -9 "$CHILD"      # tier-3 equivalent: unrecoverable death
wait "$PARENT"
RC=$?
OUT2="$(cat "$TMP")"; rm -f "$TMP"
EXP2=$'READY\nRESPAWNED\necho2:ping2\nDONE'
if [ "$OUT2" != "$EXP2" ]; then
  echo "FAIL: phase 2 (hard kill + respawn) output mismatch (rc=$RC)"
  diff <(printf '%s\n' "$EXP2") <(printf '%s\n' "$OUT2")
  exit 1
fi

# Zombie check (I1): the killed child must have been reaped — no qzjs-rt lingers.
if pgrep -g "$PARENT" qzjs-rt >/dev/null; then
  echo "FAIL: phase 2 — leftover qzjs-rt process (zombie not reaped)"
  pgrep -g "$PARENT" -af qzjs-rt
  exit 1
fi

# Zero-write contract check: startup source goes over the pipe (--script-stdin +
# opts.source), no temp script file is written. Any leftover prefix means the
# transport regressed (even if the processes already exited).
# Judge each glob with compgen -G -- `ls g1 g2` exits nonzero when any glob does not
# match, which would swallow the real regression where "the other glob matches".
if compgen -G "/tmp/qzjs-worker-*" >/dev/null \
   || compgen -G "/tmp/qzjs-rt-script-*" >/dev/null; then
  echo "FAIL: temp script file left on disk (source must go over the pipe):"
  ls -1 /tmp/qzjs-worker-* /tmp/qzjs-rt-script-* 2>/dev/null
  exit 1
fi

echo "PASS: M-P1 process-backend e2e — round-trip / >64KB round-trip / graceful-terminate / hard-kill-reap / no-temp-leak"
exit 0
