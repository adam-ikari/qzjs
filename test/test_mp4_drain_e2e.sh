#!/bin/bash
# M-P4 graceful shutdown: queued worker messages are drained before teardown.
#   1. 200 messages posted to a PROCESS worker just before the main script ends
#      are all dispatched (the worker counts them) -- without the drain the host
#      kills the worker with the queue unread.
#   2. a worker that never returns from a busy loop makes the drain time out
#      after 5s: one stderr line and a non-zero exit code.
#   3. a worker that already closed before shutdown is not treated as pending.
#   4. no residual qzjs-rt / qzjs-worker PIDs afterwards.
# Needs a real-I/O ISOLATED build (build_rt).
# Usage: test_mp4_drain_e2e.sh <path-to-qzjs>
set -u
AM=${1:-./build_rt/qzjs}
WORK=$(mktemp -d)
OUT="$WORK/count.txt"
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT
[ -x "$AM" ] || { echo "FAIL: qzjs binary not found at '$AM'"; exit 1; }
fail() { echo "FAIL: $1"; [ -n "${2:-}" ] && { echo "--- got:"; printf '%s\n' "$2"; }; exit 1; }

# Process-backend availability probe -> skip on a THREAD build.
cat > "$WORK/probe.js" <<EOF
try { new Worker('file://$WORK/echo.js'); console.log('PROC-OK'); }
catch (e) { console.log('PROC-ERR:' + e.message); }
EOF
printf 'onmessage = function (e) { postMessage(e.data); };\n' > "$WORK/echo.js"
PROBE="$(timeout 15 "$AM" "$WORK/probe.js" 2>&1)"
case "$PROBE" in
  *PROC-OK*) ;;
  *) echo "SKIP: build has no process backend -- $PROBE"; exit 0;;
esac

rt_before="$(pgrep -f 'qzjs-rt --qzjs-rt-server' | sort)"
wk_before="$(pgrep -f 'qzjs-rt --qzjs-worker' | sort)"
check_no_residual() {
    local rt_after wk_after
    rt_after="$(pgrep -f 'qzjs-rt --qzjs-rt-server' | sort)"
    wk_after="$(pgrep -f 'qzjs-rt --qzjs-worker' | sort)"
    local new_rt new_wk
    new_rt="$(comm -13 <(printf '%s\n' "$rt_before" | grep .) <(printf '%s\n' "$rt_after" | grep .) | tr '\n' ' ')"
    new_wk="$(comm -13 <(printf '%s\n' "$wk_before" | grep .) <(printf '%s\n' "$wk_after" | grep .) | tr '\n' ' ')"
    [ -z "$new_rt" ] && [ -z "$new_wk" ] || fail "residual PIDs: rt=[$new_rt] worker=[$new_wk]"
}

# -- 1: drain 200 queued messages --
cat > "$WORK/w.js" <<EOF
var n = 0;
onmessage = function () {
  n++;
  if (n === 200) qzjs.fs.writeFileSync('$OUT', '200');
};
EOF
cat > "$WORK/main.js" <<EOF
var w = new Worker('file://$WORK/w.js');
for (var i = 0; i < 200; i++) w.postMessage(i);
EOF
rm -f "$OUT"
OUTPUT="$(timeout 30 "$AM" "$WORK/main.js" 2>&1)" || fail "1 host exit" "$OUTPUT"
GOT="$(cat "$OUT" 2>/dev/null)"
[ "$GOT" = "200" ] || fail "1 queued messages lost (worker processed '$GOT' of 200)" "$OUTPUT"
check_no_residual

# -- 2: timeout path is visible (stderr + non-zero exit) --
cat > "$WORK/hang.js" <<'EOF'
onmessage = function () { for (;;) {} };
EOF
cat > "$WORK/main_hang.js" <<EOF
var w = new Worker('file://$WORK/hang.js');
w.onerror = function () {};
w.postMessage('spin');
EOF
OUTPUT="$(timeout 30 "$AM" "$WORK/main_hang.js" 2>&1)"
TIMEOUT_RC=$?
[ "$TIMEOUT_RC" -ne 0 ] || fail "2 a drain timeout must exit non-zero" "$OUTPUT"
printf '%s\n' "$OUTPUT" | grep -q 'worker shutdown drain timed out after 5s' \
    || fail "2 timeout log missing" "$OUTPUT"
check_no_residual

# -- 3: a worker that already closed before shutdown is not a drain timeout --
cat > "$WORK/close.js" <<'EOF'
close();
EOF
cat > "$WORK/main_close.js" <<EOF
var w = new Worker('file://$WORK/close.js');
setTimeout(function () {}, 300);
EOF
OUTPUT="$(timeout 15 "$AM" "$WORK/main_close.js" 2>&1)"
CLOSE_RC=$?
[ "$CLOSE_RC" -eq 0 ] || fail "3 shutdown with a self-closed worker must succeed" "$OUTPUT"
printf '%s\n' "$OUTPUT" | grep -q 'worker shutdown drain timed out' \
    && fail "3 self-closed worker caused a drain timeout" "$OUTPUT"
check_no_residual

echo "PASS: M-P4 drain e2e -- 200/200 delivered, timeout visible (exit $TIMEOUT_RC), self-closed worker OK (exit $CLOSE_RC), no residual PIDs"
