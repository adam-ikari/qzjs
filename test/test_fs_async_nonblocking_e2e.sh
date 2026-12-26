#!/bin/bash
# Async fs must stay off the event loop: with concurrent large file reads a
# 0ms timer has to fire before the reads finish. The same probe with the sync
# implementations is the mutation check -- there the reads complete before the
# timer can run. Needs a real-I/O build (build_rt), where fs work uses the
# libuv thread pool instead of mock_libuv's inline callbacks.
# Usage: test_fs_async_nonblocking_e2e.sh <path-to-qzjs>
set -u
AM=${1:-./build_rt/qzjs}
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
[ -x "$AM" ] || { echo "FAIL: qzjs binary not found at '$AM'"; exit 1; }

cat > "$WORK/probe.js" <<'JS'
const N = 8, SZ = 16 * 1024 * 1024;
const dir = "/tmp/qz-nb-" + Math.random().toString(36).slice(2);
qzjs.fs.mkdirSync(dir, { recursive: true });
const text = "x".repeat(SZ);
for (let i = 0; i < N; i++) qzjs.fs.writeFileSync(dir + "/f" + i, text);
function run(sync) {
  return new Promise((resolve) => {
    const order = [];
    const done = () => { if (order.length === 2) resolve(order.join(",")); };
    let n = 0;
    const fin = () => { n++; if (n === N) { order.push("ops"); done(); } };
    for (let i = 0; i < N; i++) {
      const p = dir + "/f" + i;
      if (sync) { qzjs.fs.readFileSync(p); Promise.resolve().then(fin); }
      else qzjs.fs.readFile(p).then(fin, fin);
    }
    setTimeout(() => { order.push("timer"); done(); }, 0);
  });
}
run(false).then((real) => run(true).then((sync) => {
  console.log("REAL " + real);
  console.log("SYNC " + sync);
  for (let i = 0; i < N; i++) qzjs.fs.unlinkSync(dir + "/f" + i);
  qzjs.fs.rmdirSync(dir);
}));
JS

out=$("$AM" "$WORK/probe.js" 2>&1)
printf '%s\n' "$out"
printf '%s\n' "$out" | grep -q '^REAL timer,ops' || { echo "FAIL: async reads blocked the timer"; exit 1; }
printf '%s\n' "$out" | grep -q '^SYNC ops,timer' || { echo "FAIL: the sync mutation did not complete before the timer"; exit 1; }
echo "PASS: fs async stays off the event loop (mutation: sync runs first)"
