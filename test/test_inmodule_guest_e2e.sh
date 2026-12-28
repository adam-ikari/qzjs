#!/bin/bash
# in-module guest async drain e2e (IN_MODULE_DESIGN.md §10.4 "import pull", M5)
#
# Build qzvm-guest (wasm32-wasi reactor -> libqzvm.wasm) and drive it by
# instantiating with the node WASI host shim: the host has no JSContext, it only
# moves bytes by ptr+len; the guest holds resolve(JSValue), and async fs
# completions are pulled back through the qz_host.drain queue. Verifies that the
# §10.4 drain shape really holds on a real machine.
#
# Usage: bash test/test_inmodule_guest_e2e.sh [build-dir]
# Deps: clang(-target wasm32-wasi) + wasi-libc + node
set -u

DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$DIR/.." && pwd)"
BUILD="${1:-$ROOT/build-inmod}"

fail() { echo "FAIL: $1"; exit 1; }

command -v node >/dev/null 2>&1 || fail "node not found"

# -- Build the guest artifact (logs stay inside the build dir, not the repo root) --
mkdir -p "$BUILD"
cmake -S "$ROOT" -B "$BUILD" -DQZ_PROFILE=in-module \
      -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/wasm32.cmake" \
      > "$BUILD/qz-guest.cfg.log" 2>&1 \
  || { cat "$BUILD/qz-guest.cfg.log"; fail "cmake configure"; }
cmake --build "$BUILD" --target qzvm-guest > "$BUILD/qz-guest.build.log" 2>&1 \
  || { cat "$BUILD/qz-guest.build.log"; fail "qzvm-guest build"; }

WASM="$(find "$BUILD" -name 'libqzvm.wasm' -print -quit)"
[ -n "$WASM" ] || fail "libqzvm.wasm not produced"
echo "guest artifact: $WASM"

# -- Driver: node WASI shim runs 3 assertions (success/reject/concurrency) --
node "$DIR/inmodule-e2e/host.mjs" --wasm "$WASM" --data "$DIR/inmodule-e2e" \
  || fail "host shim"

echo "PASS: test_inmodule_guest_e2e"
