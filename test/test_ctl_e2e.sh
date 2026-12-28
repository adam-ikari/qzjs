#!/bin/bash
# CTL-1 / CTL-2 e2e -- control-plane local endpoint + cross-process-tree routing (control-plane-design §6).
#
# Covers:
#   1. LOCAL endpoint: qzjs-ctl connects to a running qzjs (ISOLATED, host->main RT) -> round trip for four commands
#      (eval / inspect / metrics / interrupt), with the reply's correl matched to the request.
#   2. Tree routing to a worker (host -> main RT -> worker slot): a command with --target <worker slot id>
#      really executes on the worker runtime (proved by "a global set in the worker is invisible in the main RT"),
#      and reads the same marker back; the worker's metrics differ from the main RT's.
#      -- this also verifies the mapping "host-side target = main RT child slot id" has no offset:
#      the worker process's --worker-id is exactly the child slot id registered by the parent's spawn (the
#      polyfill worker.js procWorkerSeq starts at 1000, so a single-worker scenario = 1001).
#   3. A target with no matching slot -> NOT_FOUND reply (never left unanswered).
#   4. OFF setting always refuses: control_plane=off exposes no endpoint and the connection fails.
#
# Usage: bash test/test_ctl_e2e.sh [path-to-qzjs] [path-to-qzjs-ctl]
set -u
AM="${1:-./build/qzjs}"
QZCTL="${2:-./build/qzjs-ctl}"
DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$DIR/.." && pwd)"

for bin in "$AM" "$QZCTL"; do
  [ -x "$bin" ] || { echo "FAIL: binary not found: $bin"; exit 1; }
done

FIX="$(mktemp -d)"
SOCK="$FIX/ctl.sock"
QPID=""
cleanup() {
  # All qzjs started with setsid (host -> main RT -> worker tree) share one process group, and QPID is
  # that group id. Group-kill convergence: touch only this test's processes, no more global pkill -f matching (avoid killing
  # other e2e runs in parallel / unrelated qzjs-rt).
  [ -n "$QPID" ] && kill -TERM -- -"$QPID" 2>/dev/null
  sleep 0.3
  [ -n "$QPID" ] && kill -KILL -- -"$QPID" 2>/dev/null
  rm -rf "$FIX"
}
trap cleanup EXIT

fail() { echo "FAIL: $1"; [ -n "${2:-}" ] && { echo "--- got:"; printf '%s\n' "$2"; }; exit 1; }

WORKER_ID=1001   # single worker: the first ++ of procWorkerSeq(1000) -- see the file header

# -- start a running ISOLATED qzjs: the main RT runs a script and spawns one PROCESS worker --
setsid "$AM" --control-plane=local --control-pipe="$SOCK" -e "
var w = new Worker('file://$ROOT/test/mp1-e2e/worker_echo.js');
setInterval(function(){}, 100);
" > "$FIX/qzjs.out" 2>&1 &
QPID=$!

for _ in $(seq 1 50); do [ -S "$SOCK" ] && break; sleep 0.1; done
[ -S "$SOCK" ] || fail "1 endpoint socket not created" "$(cat "$FIX/qzjs.out")"

ctl() { timeout 10 "$QZCTL" --pipe "$SOCK" "$@"; }

# -- 1: four-command round trip + correl pairing --
OUT="$(ctl --correl e2e-eval eval '1+1')" || fail "1 eval rc" "$OUT"
echo "$OUT" | grep -q '"correl":"e2e-eval"' || fail "1 eval correl pairing" "$OUT"
echo "$OUT" | grep -q '"result":2' || fail "1 eval result" "$OUT"

OUT="$(ctl --correl e2e-inspect inspect '({a:1,b:[2,3]})')" || fail "1 inspect rc" "$OUT"
echo "$OUT" | grep -q '"correl":"e2e-inspect"' || fail "1 inspect correl" "$OUT"
echo "$OUT" | grep -qF '"json":"{\"a\":1,\"b\":[2,3]}"' || fail "1 inspect json" "$OUT"

OUT="$(ctl --correl e2e-metrics metrics)" || fail "1 metrics rc" "$OUT"
echo "$OUT" | grep -q '"correl":"e2e-metrics"' || fail "1 metrics correl" "$OUT"
echo "$OUT" | grep -q '"heap_bytes":' || fail "1 metrics fields" "$OUT"

OUT="$(ctl --correl e2e-int interrupt)" || fail "1 interrupt rc" "$OUT"
echo "$OUT" | grep -q '"interrupted":true' || fail "1 interrupt receipt" "$OUT"

# -- 2: tree routing to the worker (target = main RT child slot id) --
OUT="$(ctl --correl e2e-wr --target "$WORKER_ID" eval 'globalThis.__ctlE2e = "worker"; "set"')" \
  || fail "2 worker eval rc" "$OUT"
echo "$OUT" | grep -q '"ok":true' || fail "2 worker eval receipt" "$OUT"

# A global set in the worker is invisible in the main RT (proving the command really lands on the worker runtime
# rather than being executed locally by the main RT -- i.e. the target mapping has no offset).
OUT="$(ctl --correl e2e-main-read eval 'globalThis.__ctlE2e === undefined ? "absent" : "leaked"')" \
  || fail "2 mainRT read rc" "$OUT"
echo "$OUT" | grep -q '"result":"absent"' || fail "2 worker/mainRT isolation" "$OUT"

# The worker itself can read the marker back.
OUT="$(ctl --correl e2e-wr-read --target "$WORKER_ID" eval 'globalThis.__ctlE2e')" \
  || fail "2 worker read rc" "$OUT"
echo "$OUT" | grep -q '"result":"worker"' || fail "2 worker readback" "$OUT"

# The worker's metrics differ from the main RT's (different runtimes).
WOUT="$(ctl --target "$WORKER_ID" metrics)" || fail "2 worker metrics rc" "$WOUT"
MOUT="$(ctl metrics)" || fail "2 mainRT metrics rc" "$MOUT"
WH="$(printf '%s' "$WOUT" | sed -n 's/.*"heap_bytes":\([0-9]*\).*/\1/p')"
MH="$(printf '%s' "$MOUT" | sed -n 's/.*"heap_bytes":\([0-9]*\).*/\1/p')"
[ -n "$WH" ] && [ -n "$MH" ] || fail "2 metrics parse" "w=$WOUT m=$MOUT"
[ "$WH" != "$MH" ] || fail "2 worker metrics identical to mainRT (no routing?)" "$WOUT"

# -- 3: no matching slot -> NOT_FOUND (never left unanswered) --
OUT="$(ctl --target 9999 metrics)"   # rc=1 (ok:false): the reply itself must arrive
echo "$OUT" | grep -q '"code":"NOT_FOUND"' || fail "3 unknown target receipt" "$OUT"

# -- 4: OFF setting always refuses (no endpoint) --
kill -TERM -- -"$QPID" 2>/dev/null; wait "$QPID" 2>/dev/null; QPID=""
rm -f "$FIX/off.sock"
setsid "$AM" --control-plane=off --control-pipe="$FIX/off.sock" \
  -e 'setInterval(function(){}, 100)' > "$FIX/off.out" 2>&1 &
QPID=$!
sleep 1.5
if [ -S "$FIX/off.sock" ]; then
  fail "4 OFF tier must not expose an endpoint"
fi
if timeout 5 "$QZCTL" --pipe "$FIX/off.sock" metrics >/dev/null 2>&1; then
  fail "4 OFF tier connect must fail"
fi

# -- 5: coexistence with DAP (§2.3 "coexistence with DAP rules") --
# DAP attaches inside runtime_init and blocks until configuration; the endpoint must be established before that,
# otherwise the control plane is completely unavailable during a debug session. The old order (endpoint after runtime_init)
# would fail here -- that assertion is the regression guard. While DAP is paused, control commands expire per timeout_ms (§2.3
# states this explicitly), so here we only verify both channels coexist without preempting each other.
kill -TERM -- -"$QPID" 2>/dev/null; wait "$QPID" 2>/dev/null; QPID=""
rm -f "$FIX/dap.in" "$FIX/dap.sock"
mkfifo "$FIX/dap.in"
QZ_DEBUG=1 setsid "$AM" --control-plane=local --control-pipe="$FIX/dap.sock" \
  -e 'setInterval(function(){}, 100)' < "$FIX/dap.in" > "$FIX/dap.out" 2>&1 &
QPID=$!
exec 9> "$FIX/dap.in"      # keep DAP stdin open so the session does not end on EOF
for _ in $(seq 1 50); do [ -S "$FIX/dap.sock" ] && break; sleep 0.1; done
if [ ! -S "$FIX/dap.sock" ]; then
  fail "5 endpoint missing while DAP attaches" "$(cat "$FIX/dap.out")"
fi
if grep -q "Content-Length" "$FIX/dap.out" 2>/dev/null; then
  echo "       (5) DAP session active + control endpoint present"
else
  echo "       (5) no DAP output (build without QZ_DEBUG_SUPPORT?); endpoint present"
fi
exec 9>&-
kill -TERM -- -"$QPID" 2>/dev/null; wait "$QPID" 2>/dev/null; QPID=""

echo "PASS: CTL-1/CTL-2 control-plane e2e — endpoint 4 commands + correl pairing / tree routing to worker (target=$WORKER_ID, isolation + no id skew) / NOT_FOUND / OFF tier refused / DAP coexist"
