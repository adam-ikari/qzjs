#!/bin/bash
# Nested spawn e2e (§1.1 tree topology / §8.2 path-chain routing / CTL-1 path extension).
#
# Covers:
#   1. new Worker inside a worker process -> grandchild worker process: a three-level process tree (PID evidence,
#      parent-child chain host->main RT->worker->grandchild) + postMessage round trips (capability plumbing N-P1).
#   2. §8.2 port path routing: the port is transferred through the worker to the grandchild, main<->grandchild round trips across two levels
#      (the relay node "retargets and forwards" per the routing table without decoding the payload).
#   3. CTL to the grandchild: commands with --target-path <k1,k2> execute on the grandchild runtime (proved by "a global set in
#      the grandchild is invisible in the main RT / worker"), and replies are paired on the way back up the tree.
#
# Usage: bash test/test_nested_e2e.sh [path-to-qzjs] [path-to-qzjs-ctl]
set -u
AM="${1:-./build/qzjs}"
QZCTL="${2:-./build/qzjs-ctl}"
DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$DIR/.." && pwd)"
FIXI="$DIR/nested-e2e"

for bin in "$AM" "$QZCTL"; do
  [ -x "$bin" ] || { echo "FAIL: binary not found: $bin"; exit 1; }
done

FIX="$(mktemp -d)"
QPID=""
# All qzjs host processes started with setsid are registered here (each is a process group id): cleanup group-kills only
# this test's groups, no more machine-wide pkill -f matching (avoid killing parallel e2e / unrelated qzjs-rt).
# The qzjs children (mainRT/worker/grandchild) do not setsid themselves and stay in the host's group, fully covered by the group kill.
# Note: the array name GROUPS is unavailable -- it is a bash special variable (the current user's group list), and assigning/appending
# to it fails, which under set -u aborts mark_group and makes start_tree exit early.
HOST_PIDS=()
mark_group() { [ -n "$1" ] && HOST_PIDS+=("$1"); }
cleanup() {
  local g
  for g in "${HOST_PIDS[@]:-}"; do
    [ -n "$g" ] && kill -KILL -- -"$g" 2>/dev/null
  done
  rm -rf "$FIX"
}
trap cleanup EXIT
fail() { echo "FAIL: $1"; [ -n "${2:-}" ] && { echo "--- got:"; printf '%s\n' "$2"; }; exit 1; }

# The worker URLs in the fixtures are absolute in-repo paths (a legacy style, same as the mp1/mp4 fixtures)
# -- all copies are rewritten uniformly to $FIX (cross-references between fixtures must also land in the same dir, otherwise
# under a CI checkout the worker would read local dev paths).
NESTED_FIXTURES="main-nested.js main-nested-port.js main-nested-storage.js \
main-nested-cascade.js worker_spawn_child.js worker_grand_echo.js \
worker_port_relay.js worker_grand_port_echo.js worker_spawn_child_storage.js \
worker_grand_storage.js worker_spawn_child_hold.js"
for f in $NESTED_FIXTURES; do
  sed "s#file:///home/gem/project/qzjs/test/nested-e2e#file://$FIX#g" "$FIXI/$f" > "$FIX/$f"
done
# Self-check: no developer-machine absolute paths may remain in the copies (they become fatal misroutes under a CI checkout).
if grep -l "file:///home/gem/project/qzjs" "$FIX"/*.js > /dev/null 2>&1; then
  fail "fixture rewrite incomplete (developer-machine absolute paths remain)" \
       "$(grep -l 'file:///home/gem/project/qzjs' "$FIX"/*.js)"
fi

export QZ_WORKER_BACKEND=process
rm -f /tmp/qzjs-rt-script-*

# -- 1: grandchild worker process capability + three-level PIDs + round trip --
OUT="$(timeout 30 "$AM" "$FIX/main-nested.js" 2>&1)" || fail "1 nested run rc" "$OUT"
EXP=$'nested:child-grand:ping\nDONE'
[ "$OUT" = "$EXP" ] || fail "1 nested spawn round-trip" "$OUT"

# PID evidence: run a script that spawns a grandchild but does not exit, and check the three-level parent-child chain.
setsid "$AM" "$FIX/main-nested-cascade.js" > "$FIX/hold.out" 2>&1 &
HPID=$!
mark_group "$HPID"
for _ in $(seq 1 50); do grep -q READY "$FIX/hold.out" 2>/dev/null && break; sleep 0.1; done
sleep 0.6
MAINRT="$(pgrep -P "$HPID" -f 'qzjs-rt' 2>/dev/null | head -1)"
[ -n "$MAINRT" ] || fail "1 no mainRT child of host $HPID" "$(cat "$FIX/hold.out")"
WORKER="$(pgrep -P "$MAINRT" 2>/dev/null | head -1)"
[ -n "$WORKER" ] || fail "1 no worker child of mainRT $MAINRT" "$(cat "$FIX/hold.out")"
GRAND="$(pgrep -P "$WORKER" 2>/dev/null | head -1)"
[ -n "$GRAND" ] || fail "1 no grandchild child of worker $WORKER" "$(cat "$FIX/hold.out")"
[ "$MAINRT" != "$WORKER" ] && [ "$WORKER" != "$GRAND" ] && [ "$MAINRT" != "$GRAND" ] \
  || fail "1 three distinct PIDs (host=$HPID mainRT=$MAINRT worker=$WORKER grand=$GRAND)"
kill -TERM "$HPID" 2>/dev/null
sleep 0.5

# -- 2: §8.2 port path routing (across two levels via the LCA + retarget forwarding) --
OUT="$(timeout 30 "$AM" "$FIX/main-nested-port.js" 2>&1)" || fail "2 nested port rc" "$OUT"
EXP2=$'G2M:echo:hello\nDONE'
[ "$OUT" = "$EXP2" ] || fail "2 nested MessagePort two-level round-trip" "$OUT"
kill -TERM "$HPID" 2>/dev/null
for _ in $(seq 1 60); do kill -0 "$HPID" 2>/dev/null || break; sleep 0.1; done
SOCK="$FIX/ctl.sock"
setsid "$AM" --control-plane=local --control-pipe="$SOCK" -e "
var w = new Worker('file://$FIX/worker_spawn_child_hold.js');
setInterval(function(){}, 100);
" > "$FIX/q.out" 2>&1 &
QPID=$!
mark_group "$QPID"
for _ in $(seq 1 50); do [ -S "$SOCK" ] && break; sleep 0.1; done

[ -S "$SOCK" ] || fail "3 endpoint socket not created" "$(cat "$FIX/q.out")"
ctl() { timeout 10 "$QZCTL" --pipe "$SOCK" "$@"; }

# The grandchild's path = [slot the main RT gave the worker, slot the worker gave the grandchild] = 1001,1001 (see procWorkerSeq in worker.js).
# The grandchild registers with the control plane asynchronously; spawn is slow when CI is loaded, and evaluating too early
# yields NOT_FOUND. Poll until the grandchild is reachable or it times out.
for _ in $(seq 1 30); do
  OUT="$(ctl --correl n-set --target-path 1001,1001 eval "(function(){ globalThis.__GRAND__=42; return 'set-ok'; })()")" \
    && break
  sleep 0.1
done
echo "$OUT" | grep -q '"ok":true' || fail "3 eval on grandchild rc" "$OUT"
echo "$OUT" | grep -q '"correl":"n-set"' || fail "3 grandchild receipt correl" "$OUT"
echo "$OUT" | grep -q '"result":"set-ok"' || fail "3 grandchild eval executed" "$OUT"
OUT="$(ctl --target-path 1001,1001 eval "'grand:' + globalThis.__GRAND__")" \
  || fail "3 grandchild readback rc" "$OUT"
echo "$OUT" | grep -q '"result":"grand:42"' || fail "3 grandchild readback" "$OUT"
OUT="$(ctl eval "'mainrt:' + (typeof globalThis.__GRAND__)")" || fail "3 mainRT eval rc" "$OUT"
echo "$OUT" | grep -q '"result":"mainrt:undefined"' || fail "3 marker absent on mainRT" "$OUT"
OUT="$(ctl --target-path 1001 eval "'worker:' + (typeof globalThis.__GRAND__)")" \
  || fail "3 worker eval rc" "$OUT"
echo "$OUT" | grep -q '"result":"worker:undefined"' || fail "3 marker absent on worker" "$OUT"
OUT="$(ctl --target-path 1001,1001 metrics)" || fail "3 grandchild metrics rc" "$OUT"
echo "$OUT" | grep -q '"worker_count":0' || fail "3 grandchild metrics (leaf)" "$OUT"

# Group-kill the whole tree (QPID is the group id), then wait for the chain exits with in-group pgrep -- no more machine-wide
# pgrep -f matching (which mis-hits parallel e2e / unrelated qzjs-rt and causes false failures or misjudgements).
QGID="$QPID"
kill -TERM -- -"$QGID" 2>/dev/null
for _ in $(seq 1 60); do
  pgrep -g "$QGID" -f "qzjs-rt" > /dev/null 2>&1 || break
  sleep 0.1
done
if pgrep -g "$QGID" -f "qzjs-rt" > /dev/null 2>&1; then
  fail "cleanup: leftover qzjs-rt in test process group" "$(pgrep -g "$QGID" -af qzjs-rt)"
fi
QPID=""

# -- 4: §10.2 nested STORAGE (the grandchild's localStorage relays through the child to the main RT owner) --
OUT="$(timeout 30 "$AM" "$FIX/main-nested-storage.js" 2>&1)" || fail "4 nested storage rc" "$OUT"
printf '%s\n' "$OUT" | grep -q "grand:g-get=gv1" || fail "4 grandchild reads owner-set value" "$OUT"
printf '%s\n' "$OUT" | grep -q "main-sees-gkey:gval" || fail "4 owner sees grandchild write" "$OUT"
printf '%s\n' "$OUT" | grep -q "NESTED-STORAGE-DONE" || fail "4 nested storage completion" "$OUT"
# -- 5: death cascade (§9.4, two levels) --
# Start a host->main RT->worker->grandchild tree and report the three PIDs back (global PID_* / output files).
start_tree() {
  TREE_OUT="$FIX/tree.out"
  : > "$TREE_OUT"
  setsid "$AM" "$FIX/main-nested-cascade.js" > "$TREE_OUT" 2>&1 &
  TREE_HOST=$!
  mark_group "$TREE_HOST"
  for _ in $(seq 1 60); do grep -q READY "$TREE_OUT" 2>/dev/null && break; sleep 0.1; done
  sleep 0.6
  PID_MAINRT="$(pgrep -P "$TREE_HOST" -f 'qzjs-rt' 2>/dev/null | head -1)"
  PID_WORKER="$(pgrep -P "$PID_MAINRT" 2>/dev/null | head -1)"
  PID_GRAND="$(pgrep -P "$PID_WORKER" 2>/dev/null | head -1)"
  [ -n "$PID_MAINRT" ] && [ -n "$PID_WORKER" ] && [ -n "$PID_GRAND" ] \
    || fail "5 tree not up (host=$TREE_HOST mainRT=$PID_MAINRT worker=$PID_WORKER grand=$PID_GRAND)" "$(cat "$TREE_OUT")"
}
zombies() { ps -eo pgid=,stat=,comm= 2>/dev/null | awk -v g="$TREE_HOST" '$1==g && $3=="qzjs-rt" && $2 ~ /Z/' | wc -l; }

# 5a: kill the grandchild -> the child (worker) reaps it, main RT/worker stay alive, zero zombies.
start_tree
kill -9 "$PID_GRAND" 2>/dev/null
for _ in $(seq 1 60); do kill -0 "$PID_GRAND" 2>/dev/null || break; sleep 0.1; done
kill -0 "$PID_GRAND" 2>/dev/null && fail "5a grandchild survived its own kill"
kill -0 "$PID_WORKER" 2>/dev/null || fail "5a worker died when grandchild was killed"
kill -0 "$PID_MAINRT" 2>/dev/null || fail "5a mainRT died when grandchild was killed"
[ "$(zombies)" = "0" ] || fail "5a zombies after grandchild reap: $(zombies)"

# 5b (new tree): kill the worker -> the grandchild kills itself as an orphan per §9.4 + the main RT sees an error and stays alive.
KGID="$TREE_HOST"; kill -TERM "$KGID" 2>/dev/null
for _ in $(seq 1 60); do pgrep -g "$KGID" -f qzjs-rt >/dev/null 2>&1 || break; sleep 0.1; done
start_tree
kill -9 "$PID_WORKER" 2>/dev/null
for _ in $(seq 1 80); do kill -0 "$PID_GRAND" 2>/dev/null || break; sleep 0.1; done
kill -0 "$PID_GRAND" 2>/dev/null && fail "5b grandchild orphan survived worker death (§9.4 chain)"
kill -0 "$PID_MAINRT" 2>/dev/null || fail "5b mainRT died when worker was killed"
for _ in $(seq 1 60); do grep -q "MAINRT-ONERROR:" "$TREE_OUT" 2>/dev/null && break; sleep 0.1; done
grep -q "MAINRT-ONERROR:" "$TREE_OUT" || fail "5b mainRT onerror on worker death (§9.3)" "$(cat "$TREE_OUT")"

# 5c (new tree): kill the host -> main RT + worker + grandchild all exit down the chain (§9.4).
KGID="$TREE_HOST"; kill -TERM "$KGID" 2>/dev/null
for _ in $(seq 1 60); do pgrep -g "$KGID" -f qzjs-rt >/dev/null 2>&1 || break; sleep 0.1; done
start_tree
KGID="$TREE_HOST"; kill -9 "$KGID" 2>/dev/null
for _ in $(seq 1 80); do pgrep -g "$KGID" -f qzjs-rt >/dev/null 2>&1 || break; sleep 0.1; done
if pgrep -g "$KGID" -f qzjs-rt > /dev/null 2>&1; then
  fail "5c two-level chain death incomplete" "$(pgrep -g "$KGID" -af qzjs-rt)"
fi
[ "$(zombies)" = "0" ] || fail "5c zombies after host kill: $(zombies)"

echo "PASS: nested spawn e2e -- three-level process tree (PID evidence) / worker<->grandchild postMessage / §8.2 port path across two levels via the LCA / CTL --target-path to the grandchild + receipt pairing / §10.2 STORAGE grandchild->main RT relay / §9.4 two-level death cascade (reap/orphan suicide/chain) no zombie no leftovers"
