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
        break
    fi
done
if [ -n "$CHILD" ]; then
    echo "FAIL: qzjs-rt child $CHILD still alive 15s after parent death"
    exit 1
fi

# Regression: with unread data pending from the parent, the watchdog must still
# see the hangup. Polling for POLLIN + MSG_PEEK used to spin on the pending byte
# and never reach HUP, so the child stayed alive.
RT="$(dirname "$AM")/qzjs-rt"
[ -x "$RT" ] || { echo "FAIL: qzjs-rt binary not found at '$RT'"; exit 1; }
python3 - "$RT" "$WORK/spin.js" <<'PY'
import json, os, socket, struct, subprocess, sys, time
rt, script = sys.argv[1], sys.argv[2]

def frame(data):
    return struct.pack('<I', len(data)) + data

def envelope(target, payload):
    out = bytearray(48 + len(payload))
    struct.pack_into('<I', out, 0, 20)
    struct.pack_into('<HHHHHH', out, 4, 14, 24, 4, 8, 12, 16)
    struct.pack_into('<H', out, 16, 20)
    struct.pack_into('<i', out, 20, 16)
    struct.pack_into('<i', out, 24, 1)
    struct.pack_into('<i', out, 28, target)
    struct.pack_into('<b', out, 32, 3)      # CONTROL
    struct.pack_into('<I', out, 36, 8)      # payload uoffset -> vector at +44
    struct.pack_into('<i', out, 40, 0)      # corr
    struct.pack_into('<I', out, 44, len(payload))
    out[48:] = payload
    return bytes(out)

parent_sock, child_sock = socket.socketpair()
child_fd = child_sock.fileno()
os.set_inheritable(child_fd, True)
proc = subprocess.Popen(
    [rt, '--qzjs-rt-server', '--parent-fd', str(child_fd), '--script', script],
    pass_fds=(child_fd,), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
child_sock.close()

def read_exact(n):
    buf = b''
    while len(buf) < n:
        chunk = parent_sock.recv(n - len(buf))
        if not chunk:
            raise RuntimeError('handshake EOF')
        buf += chunk
    return buf

try:
    parent_sock.settimeout(5)
    (hlen,) = struct.unpack('<I', read_exact(4))
    hs = read_exact(hlen)
    hs_id = json.loads(hs[48:].decode())['id']
    parent_sock.sendall(frame(envelope(hs_id, b'{"ok":1,"v":1}')))
    # Wait until the child is spinning in JS, then leave bytes unread in its
    # receive buffer and close our end (HUP with pending data).
    time.sleep(0.5)
    parent_sock.sendall(b'pending')
    parent_sock.close()
    try:
        rc = proc.wait(timeout=8)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()
        print('FAIL: qzjs-rt child stayed alive with pending data after parent close')
        sys.exit(1)
    if rc not in (0, 1):
        print(f'FAIL: qzjs-rt child exited abnormally (rc={rc})')
        sys.exit(1)
    print('PASS: qzjs-rt child exited with pending data after parent close')
finally:
    try:
        parent_sock.close()
    except OSError:
        pass
    if proc.poll() is None:
        proc.kill()
        proc.wait()
PY
