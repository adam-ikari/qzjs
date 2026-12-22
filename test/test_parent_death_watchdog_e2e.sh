#!/bin/bash
# Parent-death watchdog e2e: a script that spins on the main RT thread can never
# process the parent-fd EOF callback, so only the watchdog thread can make the
# runtime exit. The CLI parent is killed and the RT child must disappear.
# Usage: test_parent_death_watchdog_e2e.sh <path-to-qzjs>
set -u
AM=${1:-./build_rt/qzjs}
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
AM="$(cd "$(dirname "$AM")" && pwd)/$(basename "$AM")"
WORK="$(mktemp -d)"
CHILD=""
PARENT=""
cleanup() {
    [ -n "$CHILD" ] && kill -9 "$CHILD" 2>/dev/null
    [ -n "$PARENT" ] && kill -9 "$PARENT" 2>/dev/null
    rm -rf "$WORK"
}
trap cleanup EXIT

[ -x "$AM" ] || { echo "FAIL: qzjs binary not found at '$AM'"; exit 1; }
printf 'while (true) {}\n' > "$WORK/spin.js"

"$AM" "$WORK/spin.js" >/dev/null 2>&1 &
PARENT=$!
sleep 1
CHILD=$(ps --ppid "$PARENT" -o pid= | head -1 | tr -d ' ')
if [ -z "$CHILD" ]; then
    echo "SKIP: no qzjs-rt child was spawned"
    exit 0
fi
# The script spins on the RT main thread: without the watchdog the EOF callback
# never runs and the orphan stays alive forever.
disown "$PARENT" 2>/dev/null
kill -9 "$PARENT"
PARENT=""
for _ in $(seq 1 15); do
    sleep 1
    if ! kill -0 "$CHILD" 2>/dev/null; then
        echo "PASS: qzjs-rt child exited after parent death"
        CHILD=""
        exit 0
    fi
done
echo "FAIL: qzjs-rt child $CHILD still alive 15s after parent death"
exit 1
