#!/bin/bash
# M-R2 composition-model PROCESS backend e2e (§14.3): regresses on a real process
# worker that "contexts xN and workers xN coexist orthogonally" -- ctx
# suspend/resume/destroy interleaved with worker postMessage, no deadlock, no
# message lost, both axes correct; the worker belongs to rt (graceful exit after
# terminate, no leftover child).
#
# THREAD baseline (mock offline determinism) is test/test_context_worker_composition_gtest.cpp;
# this script lands §14.3 "regress the same scenario on the process backend once M-P1 merges".
# Usage: bash test/test_mr2_composition_e2e.sh <path-to-qzjs>
set -u
AM="${1:-./build_e2e/qzjs}"
DIR="$(cd "$(dirname "$0")/mr2-e2e" && pwd)"
export QZ_WORKER_BACKEND=process

# worker URLs in the fixture are repo-absolute paths (same convention as mp1-e2e) --
# CI's checkout is not at that path, so rewrite them to this repo root in a temp copy
# (the fixture itself is untouched).
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
FIX="$(mktemp -d)"
STATE=/tmp/qzjs-mr2-state.bin
trap 'rm -rf "$FIX"; rm -f "$STATE"' EXIT
sed "s#file:///home/gem/project/qzjs#file://$ROOT#g" \
    "$DIR/main-mr2-composition.js" > "$FIX/main-mr2-composition.js"
grep -q "file://$ROOT/test/mr2-e2e/" "$FIX/main-mr2-composition.js" \
  || { echo "FAIL: fixture path rewrite"; exit 1; }

if [ ! -x "$AM" ]; then
  echo "FAIL: qzjs binary not found at '$AM'"
  exit 1
fi

rm -f "$STATE"
# setsid in the background (to get the process group id); the later worker-leftover
# check is restricted to this group, not a machine-wide pgrep -f.
setsid timeout 30 "$AM" "$FIX/main-mr2-composition.js" > "$FIX/mr2.out" 2>&1 &
P1=$!
wait "$P1"; RC=$?
OUT="$(cat "$FIX/mr2.out")"
EXP=$'echoes:6\nDONE'
if [ "$OUT" != "$EXP" ]; then
  echo "FAIL: composition e2e output mismatch (rc=$RC)"
  diff <(printf '%s\n' "$EXP") <(printf '%s\n' "$OUT")
  exit 1
fi

# Suspend state really hit disk: suspend actually ran (not silently skipped)
if [ ! -s "$STATE" ]; then
  echo "FAIL: suspend state file missing/empty ($STATE)"
  exit 1
fi

# No leftover process workers: both workers were terminated and reaped (2s grace for graceful exit)
for _ in $(seq 1 20); do
  pgrep -g "$P1" -f -- '--qzjs-worker' >/dev/null || break
  sleep 0.1
done
if pgrep -g "$P1" -f -- '--qzjs-worker' >/dev/null; then
  echo "FAIL: leftover process worker (not reaped)"
  pgrep -g "$P1" -af -- '--qzjs-worker'
  exit 1
fi

echo "PASS: M-R2 composition e2e (PROCESS backend) — ctx suspend/resume/destroy interleaved with worker messages"
exit 0
