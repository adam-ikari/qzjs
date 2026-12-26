#!/bin/bash
# M-P7 mailbox contract e2e (the direct coverage gate after the host-sovereignty flip).
# Runs the C harness on a real ISOLATED build (QZ_BUILD_TESTS=OFF) -- it is the host:
# zero callbacks, zero libuv, and all outgoing messages are consumed from the per-rt mailbox via qz_recv_message.
# Assertions: ping from the owner thread needs no drive / 2000-frame flood FIFO+spill / mailbox empty after wait_idle /
# the error frame from kill -9 on the main RT is obtained by the first recv after wait_idle (I4 timing gate) / SIGSTOP
# freeze destroy budget <=3s (three-stage termination on the library host-side thread, I5(2); the library's graceful setting is 2000ms,
# and the old 6s budget was 3x that) / pre-ready frames obtained by the first drain
# + send-back safety (H1 tripwire) / qz_message_fd readability hint + three-step protocol termination +
# lost-wakeup immunity under stress / two instances' mailboxes and fds are independent without crosstalk.
# Usage: bash test/test_mp7_mailbox_e2e.sh <path-to-qzjs>
# Each case is wrapped in timeout 120: the script's killer relies on pgrep hits, and if nothing hits,
# the main RT with its setInterval never goes idle and the harness's wait_idle/join would wait forever --
# with no bound, one assertion failure balloons into a whole job hanging until the timeout (124 is also judged a failure).
set -u
AM="${1:-./build/qzjs}"
BUILD_DIR="$(cd "$(dirname "$AM")" && pwd)"
H="$BUILD_DIR/qz_mp7_mailbox_e2e"

fail() { echo "FAIL: $1"; [ -n "${2:-}" ] && { echo "--- got:"; echo "$2"; }; exit 1; }

[ -x "$H" ] || fail "harness not found at '$H' (needs an ISOLATED + QZ_BUILD_TESTS=OFF build)"

# The leftover check is **not done here**. It used to count the whole machine with `pgrep -x qzjs-rt | wc -l`: on a shared
# runner another job starting a qzjs-rt gives a false red AFTER > BEFORE, and with pgrep missing both sides are 0,
# which silently makes the check vacuously true. The correct scope is "the harness's own subtree", which only the harness knows --
# so it moved into main in mailbox_e2e.c (pgrep -P <own pid>).
# But pgrep is the premise of that self-check, so if it is missing we must error explicitly instead of silently passing.
command -v pgrep >/dev/null 2>&1 || fail "pgrep is not on PATH: the leftover self-check depends on it, so missing means no check"

# -- basic: ping needs no drive / flood FIFO / mailbox empty after wait_idle --
OUT="$(timeout 120 "$H" basic 2>&1)"; RC=$?
[ $RC -eq 0 ] || fail "basic mode (ping/flood/mailbox empty)" "$OUT"
# Markers must be grepped up to the colon: the harness has both `ok (1)` and `ok (1)b`, so "ok (1)" would be
# satisfied by (1)b, and deleting the printf for (1) would leave this gate green.
echo "$OUT" | grep -q "ok 1:" || fail "basic is missing the (1) ping-needs-no-drive assertion" "$OUT"
echo "$OUT" | grep -q "ok 2:" || fail "basic is missing the (2) flood assertion" "$OUT"
echo "$OUT" | grep -q "ok 3:" || fail "basic is missing the (3) mailbox-empty assertion" "$OUT"
echo "$OUT" | grep -q "ok 1b:" || fail "basic is missing the (1)b mailbox-empty-after-ping assertion" "$OUT"
echo "$OUT" | grep -q "ok 4:" || fail "basic is missing the (4) teardown drain assertion" "$OUT"

# -- crash: kill -9 the main RT -> the first recv after wait_idle returns the error frame --
OUT="$(timeout 120 "$H" crash 2>&1)"; RC=$?
[ $RC -eq 0 ] || fail "crash mode (error frame receivable after wait_idle)" "$OUT"

# -- hung: SIGSTOP freezes the main RT -> destroy wall-clock budget (frozen on the library thread) --
OUT="$(timeout 120 "$H" hung 2>&1)"; RC=$?
if [ $RC -eq 77 ]; then
    echo "SKIP: hung mode —— $OUT"       # environment cannot test this (e.g. container without /proc mounted), not a failure
elif [ $RC -eq 0 ]; then
    :
else
    fail "hung mode (frozen destroy budget)" "$OUT"
fi

# -- replay: pre-ready frames obtained by the first drain + send-back inside create is safe (H1) --
OUT="$(timeout 120 "$H" replay 2>&1)"; RC=$?
[ $RC -eq 0 ] || fail "replay mode (pre-ready enqueue + send-back)" "$OUT"
echo "$OUT" | grep -q "ok 6:" || fail "replay is missing the (6) combined assertion" "$OUT"

# -- fd: readability hint + three-step protocol termination + lost-wakeup immunity under stress --
OUT="$(timeout 120 "$H" fd 2>&1)"; RC=$?
[ $RC -eq 0 ] || fail "fd mode (message_fd + consumption protocol)" "$OUT"
echo "$OUT" | grep -q "ok 7a:" || fail "fd is missing the (7)a readability-hint assertion" "$OUT"
echo "$OUT" | grep -q "ok 7b+7c:" || fail "fd is missing the (7)b+(7)c protocol stress assertion" "$OUT"

# -- dual: two instances' mailboxes/fds are independent --
OUT="$(timeout 120 "$H" dual 2>&1)"; RC=$?
[ $RC -eq 0 ] || fail "dual mode (two instances' mailboxes independent)" "$OUT"
echo "$OUT" | grep -q "ok 8a:" || fail "dual is missing the (8)a fd-independence assertion" "$OUT"
echo "$OUT" | grep -q "ok 8b:" || fail "dual is missing the (8)b interleaved-FIFO assertion" "$OUT"
# Likewise: the harness has both `ok (8)c` (all pings return 0) and `ok (8)c'` (mailbox empty after ping),
# and "ok (8)c" is a substring of "ok (8)c'", so only a grep up to the colon pins (8)c itself.
echo "$OUT" | grep -q "ok 8c:" || fail "dual is missing the (8)c all-pings-return-0 assertion" "$OUT"
echo "$OUT" | grep -q "ok 8c':" || fail "dual is missing the (8)c' mailbox-empty-after-ping assertion" "$OUT"

echo "PASS: M-P7 mailbox e2e -- ping needs no drive / 2000-frame FIFO+spill / mailbox empty after wait_idle / kill-9 error frame obtained by first recv after wait_idle / within the frozen destroy budget (three-stage termination on the library thread) / pre-ready frames by first drain + send-back without crash / fd readability hint + three-step protocol lost-wakeup immunity / two instances' mailbox and fd independent / no leftover main RT (within this process subtree)"
