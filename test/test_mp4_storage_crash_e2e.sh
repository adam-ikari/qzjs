#!/bin/bash
# M-P4 e2e -- single-owner storage proxy (§10.2) + crash recovery/orphan reclamation (§9.3/§9.4)
# Real-process path (default ISOLATED build, QZ_WORKER_BACKEND=process):
#   1. Cross-process storage: localStorage.* inside the worker goes through a synchronous RPC with a kind=STORAGE envelope to
#      the main RT owner -- consistent across processes (worker writes, main RT reads; main RT writes, worker reads),
#      synchronous API semantics (including the QuotaExceededError exception shape), persisted to disk
#   2. Worker crash (kill -9) -> main RT gets fd EOF -> dispatches onerror (§9.3) + the main RT
#      keeps living and spawns a new worker; the child is reaped (no zombie)
#   3. Worker closes voluntarily -> silent (no false onerror)
#   4. Main RT crash (kill -9) -> host message_cb gets {type:'error'} (§9.3) + non-zero exit code
#      + the worker kills itself in a chain (§9.4, nothing left behind)
#   5. Host killed -> main RT + worker kill themselves (§6.4/§9.4 orphan reclamation, no leaked processes)
#   6. Flood: 2000 cross-process round trips with no loss (exact count + checksum), process exits cleanly
# Usage: bash test/test_mp4_storage_crash_e2e.sh <path-to-qzjs>
set -u
AM="${1:-./build/qzjs}"
DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$DIR/.." && pwd)"
FIX="$(mktemp -d)"
TMPLS="$(mktemp -d)"
export QZ_WORKER_BACKEND=process
HOSTPID=""

cleanup() {
  [ -n "$HOSTPID" ] && kill -9 "$HOSTPID" 2>/dev/null
  rm -rf "$FIX" "$TMPLS"
}
trap cleanup EXIT

[ -x "$AM" ] || { echo "FAIL: qzjs binary not found at '$AM'"; exit 1; }
fail() { echo "FAIL: $1"; [ -n "${2:-}" ] && { echo "--- got:"; printf '%s\n' "$2"; }; exit 1; }

# Fixtures use the __ROOT__ placeholder (replaced with the repo root at run time, portable in CI)
for f in "$DIR"/mp4-e2e/*.js; do
  sed "s#__ROOT__#$ROOT#g" "$f" > "$FIX/$(basename "$f")"
done

# Process backend availability probe (under a THREAD build processSpawn errors explicitly instead of degrading silently) -> skip
cat > "$FIX/probe.js" <<EOF
try { new Worker('file://$ROOT/test/mp4-e2e/worker_echo.js'); console.log('PROC-OK'); }
catch (e) { console.log('PROC-ERR:' + e.message); }
EOF
PROBE="$(timeout 15 "$AM" "$FIX/probe.js" 2>&1)"
case "$PROBE" in
  *PROC-OK*) ;;
  *) echo "SKIP: build has no process backend -- $PROBE"; exit 0;;
esac

# -- 1: cross-process storage (worker proxy -> main RT owner, §10.2) --
export QZ_LOCALSTORAGE_FILE="$TMPLS/ls.json"
OUT="$(timeout 30 "$AM" "$FIX/main_storage.js" 2>&1)" || fail "1 storage run"
printf '%s\n' "$OUT" | grep -q "xproc:get=v1"        || fail "1 worker reads mainRT value" "$OUT"
printf '%s\n' "$OUT" | grep -q "|len=2|"            || fail "1 worker length" "$OUT"
printf '%s\n' "$OUT" | grep -q "|key0=k1|"          || fail "1 worker key(n)" "$OUT"
printf '%s\n' "$OUT" | grep -q "|missing=null|"     || fail "1 missing key → null" "$OUT"
printf '%s\n' "$OUT" | grep -q "|quota=QuotaExceededError|" || fail "1 quota DOMException across processes" "$OUT"
printf '%s\n' "$OUT" | grep -q "|after-remove=null" || fail "1 removeItem" "$OUT"
printf '%s\n' "$OUT" | grep -q "main-sees:wval"     || fail "1 mainRT reads worker write (cross-process consistency)" "$OUT"
printf '%s\n' "$OUT" | grep -q "main-len:1"         || fail "1 mainRT length after worker remove" "$OUT"
printf '%s\n' "$OUT" | grep -q "main-removed:null"  || fail "1 mainRT sees worker removeItem" "$OUT"
printf '%s\n' "$OUT" | grep -q "STORAGE-DONE"       || fail "1 done" "$OUT"
grep -q '"wkey":"wval"' "$TMPLS/ls.json" 2>/dev/null || fail "1 owner persisted worker write" "$(cat "$TMPLS/ls.json" 2>/dev/null)"
printf '%s\n' "$OUT" | grep -q "|ss-get=sval|"          || fail "1 worker sessionStorage get" "$OUT"
printf '%s\n' "$OUT" | grep -q "|ss-len=1|"             || fail "1 worker sessionStorage length" "$OUT"
printf '%s\n' "$OUT" | grep -q "|ss-isolated=null|"     || fail "1 sessionStorage isolated from localStorage" "$OUT"
printf '%s\n' "$OUT" | grep -q "|ss-quota=QuotaExceededError$" || fail "1 sessionStorage quota" "$OUT"
printf '%s\n' "$OUT" | grep -q "main-ss-sees:sval"      || fail "1 mainRT reads worker sessionStorage write" "$OUT"
printf '%s\n' "$OUT" | grep -q "main-ss-isolated:null"  || fail "1 mainRT sessionStorage isolated from localStorage" "$OUT"
printf '%s\n' "$OUT" | grep -q "main-ls-isolated:null"  || fail "1 mainRT localStorage isolated from sessionStorage" "$OUT"
grep -q '"skey"' "$TMPLS/ls.json" 2>/dev/null && fail "1 sessionStorage leaked into localStorage file" "$(cat "$TMPLS/ls.json" 2>/dev/null)"

# -- 2: worker crash injection (kill -9) -> main RT onerror + keeps going + reaps --
"$AM" "$FIX/main_worker_crash.js" > "$FIX/crash.out" 2>&1 &
HOSTPID=$!
for _ in $(seq 1 100); do
  grep -q "WORKER-READY" "$FIX/crash.out" 2>/dev/null && break
  kill -0 "$HOSTPID" 2>/dev/null || break
  sleep 0.1
done
MAINPID="$(pgrep -P "$HOSTPID" -f 'qzjs-rt' 2>/dev/null | head -1)"
[ -n "$MAINPID" ] || fail "2 no mainRT child of host $HOSTPID" "$(cat "$FIX/crash.out")"
WKPID="$(pgrep -P "$MAINPID" 2>/dev/null | head -1)"
[ -n "$WKPID" ] || fail "2 no worker child of mainRT $MAINPID" "$(cat "$FIX/crash.out")"
kill -9 "$WKPID" 2>/dev/null || fail "2 kill -9 worker $WKPID failed"
for _ in $(seq 1 150); do
  grep -q "CRASH-DONE" "$FIX/crash.out" 2>/dev/null && break
  kill -0 "$HOSTPID" 2>/dev/null || break
  sleep 0.1
done
OUT="$(cat "$FIX/crash.out" 2>/dev/null)"
printf '%s\n' "$OUT" | grep -q "ONERROR:Worker process exited unexpectedly" || fail "2 mainRT onerror after worker crash (§9.3)" "$OUT"
printf '%s\n' "$OUT" | grep -q "after-crash:echo:ping" || fail "2 fresh worker works after crash" "$OUT"
printf '%s\n' "$OUT" | grep -q "CRASH-DONE" || fail "2 crash phase done" "$OUT"
# Reaping (no zombie): the SIGKILLed worker must already be reaped by the parent's waitpid
for _ in $(seq 1 50); do kill -0 "$WKPID" 2>/dev/null || break; sleep 0.1; done
kill -0 "$WKPID" 2>/dev/null && fail "2 zombie: worker $WKPID still present (not reaped)"
wait "$HOSTPID" 2>/dev/null || fail "2 host exited abnormally after worker crash" "$OUT"
HOSTPID=""

# -- 3: worker closes voluntarily -> silent (does not report a crash) --
OUT="$(timeout 20 "$AM" "$FIX/main_selfclose.js" 2>&1)" || fail "3 selfclose run" "$OUT"
printf '%s\n' "$OUT" | grep -q "WORKER-READY" || fail "3 worker ready" "$OUT"
printf '%s\n' "$OUT" | grep -q "SELFCLOSE-DONE" || fail "3 selfclose done" "$OUT"
printf '%s\n' "$OUT" | grep -q "SPURIOUS-ONERROR" && fail "3 self-close must not fire onerror" "$OUT"

# -- 4: main RT crash (kill -9) -> host message_cb error (§9.3) + worker chain suicide --
"$AM" "$FIX/main_mainrt_hold.js" > "$FIX/rt.out" 2>&1 &
HOSTPID=$!
for _ in $(seq 1 100); do
  grep -q "WORKER-READY" "$FIX/rt.out" 2>/dev/null && break
  kill -0 "$HOSTPID" 2>/dev/null || break
  sleep 0.1
done
MAINPID="$(pgrep -P "$HOSTPID" -f 'qzjs-rt' 2>/dev/null | head -1)"
WKPID="$(pgrep -P "$MAINPID" 2>/dev/null | head -1)"
[ -n "$MAINPID" ] && [ -n "$WKPID" ] || fail "4 PID evidence (main=$MAINPID worker=$WKPID)"
kill -9 "$MAINPID" 2>/dev/null || fail "4 kill -9 mainRT $MAINPID failed"
wait "$HOSTPID"; RC=$?
HOSTPID=""
OUT="$(cat "$FIX/rt.out" 2>/dev/null)"
printf '%s\n' "$OUT" | grep -q "main-runtime-process-exited-unexpectedly" || fail "4 host message_cb error on mainRT crash (§9.3)" "$OUT"
[ "$RC" -ne 0 ] || fail "4 host exit code must be non-zero on mainRT crash (got $RC)" "$OUT"
# Chain death (§9.4): the worker's parent-fd ends with the main RT -> it kills itself; neither is left behind
for _ in $(seq 1 50); do
  kill -0 "$MAINPID" 2>/dev/null || { kill -0 "$WKPID" 2>/dev/null || break; }
  sleep 0.1
done
kill -0 "$WKPID" 2>/dev/null && fail "4 orphan worker $WKPID survived mainRT death (chain death §9.4)"
kill -0 "$MAINPID" 2>/dev/null && fail "4 killed mainRT $MAINPID still present (zombie?)"

# -- 5: host killed -> main RT + worker kill themselves (§6.4/§9.4 orphan reclamation) --
"$AM" "$FIX/main_mainrt_hold.js" > "$FIX/orph.out" 2>&1 &
HOSTPID=$!
for _ in $(seq 1 100); do
  grep -q "WORKER-READY" "$FIX/orph.out" 2>/dev/null && break
  kill -0 "$HOSTPID" 2>/dev/null || break
  sleep 0.1
done
MAINPID="$(pgrep -P "$HOSTPID" -f 'qzjs-rt' 2>/dev/null | head -1)"
WKPID="$(pgrep -P "$MAINPID" 2>/dev/null | head -1)"
[ -n "$MAINPID" ] && [ -n "$WKPID" ] || fail "5 PID evidence (main=$MAINPID worker=$WKPID)"
kill -9 "$HOSTPID" 2>/dev/null || fail "5 kill -9 host $HOSTPID failed"
HOSTPID=""
for _ in $(seq 1 100); do kill -0 "$MAINPID" 2>/dev/null || break; sleep 0.1; done
kill -0 "$MAINPID" 2>/dev/null && fail "5 orphan mainRT $MAINPID survived host death (§6.4)"
for _ in $(seq 1 100); do kill -0 "$WKPID" 2>/dev/null || break; sleep 0.1; done
kill -0 "$WKPID" 2>/dev/null && fail "5 orphan worker $WKPID survived host death (§9.4)"

# -- 6: flood 2000 cross-process round trips, no loss (exact count + checksum) --
cat > "$FIX/flood.js" <<EOF
var keep = setInterval(function () {}, 50);
var w = new Worker('file://$ROOT/test/mp4-e2e/worker_echo.js');
var N = 2000, got = 0, sum = 0;
w.onmessage = function (e) {
  var m = String(e.data);
  if (m.indexOf('echo:') === 0) { got++; sum += Number(m.slice(5)); }
  if (got === N) { console.log('FLOOD:' + got + ':' + sum); clearInterval(keep); }
};
for (var i = 1; i <= N; i++) w.postMessage(String(i));
EOF
OUT="$(timeout 90 "$AM" "$FIX/flood.js" 2>&1)" || fail "6 flood run" "$OUT"
printf '%s\n' "$OUT" | grep -q "FLOOD:2000:2001000" || fail "6 flood lossless (2000 × sum 2001000)" "$OUT"

echo "PASS: M-P4 storage single-owner proxy (§10.2) + crash recovery (worker kill -9 onerror / self-close silent / mainRT kill host error + chain death / host kill orphan reclaim) + 2000-msg flood lossless"
