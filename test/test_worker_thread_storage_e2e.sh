#!/bin/bash
# THREAD worker: no Web Storage, and touching it must not hang.
#
# Web Storage in a worker is a synchronous RPC to the owner (local-storage.js
# §B), and only the PROCESS backend has the transport for it. A THREAD worker
# is supposed to see no localStorage at all ("conservative default: workers
# have no DOM"), so the access must fail fast with an ordinary TypeError.
#
# Regression (ROADMAP K2): the worker runtime's qz_config_t is calloc-zeroed
# and qz_worker_create inherited only random_seed / memory_limit / CA. In
# ISOLATED builds the zero value of worker_backend is PROCESS, so a THREAD
# worker reported 'process' from pal.workerBackend(); local-storage.js then
# mounted the synchronous proxy, and the first access blocked forever in
# storageSync (a thread worker has no IPC channel to the owner).
#
# Usage: bash test/test_worker_thread_storage_e2e.sh <path-to-qzjs>
set -u
AM="${1:-./build/qzjs}"
FIX="$(mktemp -d)"
trap 'rm -rf "$FIX"' EXIT

[ -x "$AM" ] || { echo "FAIL: qzjs binary not found at '$AM'"; exit 1; }

cat > "$FIX/w.js" <<'JS'
onmessage = function () {
  var r = 'typeof=' + typeof localStorage;
  try { localStorage.length; r += ' len=no-throw'; }
  catch (e) { r += ' len-threw=' + (e && e.name); }
  r += ' session=' + typeof sessionStorage;
  postMessage(r);
};
JS

cat > "$FIX/main.js" <<'JS'
var keep = setInterval(function () {}, 50);
var w = new Worker('file://__FIX__/w.js');
w.onmessage = function (e) { console.log(e.data); clearInterval(keep); };
w.onerror = function (e) { console.log('worker-error:' + (e && e.message)); clearInterval(keep); };
w.postMessage('go');
JS
sed -i "s#__FIX__#$FIX#g" "$FIX/main.js"

OUT="$(QZ_WORKER_BACKEND=thread QZ_LOCALSTORAGE_FILE="$FIX/ls.json" \
    timeout 15 "$AM" "$FIX/main.js" 2>&1)"
RC=$?

# A timeout (124) is the K2 hang: the worker took the process storage path.
[ "$RC" = 0 ] || {
  echo "FAIL: thread run exit $RC (124 = THREAD worker blocked in storageSync)"
  [ -n "$OUT" ] && printf '%s\n' "$OUT"
  exit 1
}
# Contract, not a specific error class: no storage exists, and touching it
# throws synchronously (ReferenceError once the lazy accessor is gone,
# TypeError if it still resolves to undefined) instead of blocking.
case "$OUT" in
  *'typeof=undefined'*'len-threw='*'session=undefined'*) ;;
  *) echo "FAIL: THREAD worker should have no Web Storage, got: $OUT"; exit 1;;
esac
echo "PASS: THREAD worker has no Web Storage and fails fast ($OUT)"
