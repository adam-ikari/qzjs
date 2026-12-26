#!/bin/bash
# WAMR source-level debug e2e -- a custom lldb consumes DWARF and `b <file>.ts:N` hits.
#
# This is the only end-to-end proof that "the DWARF section is consumed by a real debug frontend" (for offset-level RSP breakpoints see
# test_wamr_debug_rsp.sh; this script verifies that lldb reads DWARF from the remote module, resolves a breakpoint
# address from a source line number, and hits). lldb is not a build dependency: this script only runs when the prerequisites are present.
#
# Prerequisites (either one, neither a repo dependency):
#   1) Prebuilt WAMR lldb (recommended, no patching and rebuilding):
#      https://github.com/bytecodealliance/wasm-micro-runtime/releases
#      asset name wamr-lldb-<ver>-x86_64-ubuntu-<os>.tar.gz -> extract into WAMR_LLDB_DIR
#   2) Build your own: LLVM release/13.x + deps/wamr/build-scripts/lldb_wasm.patch
#
# Usage: bash test/test_wamr_debug_source.sh [build-dir] [lldb-dir]
#   lldb-dir defaults to $ROOT/.tools/wamr-lldb (containing bin/lldb, lib/)
# When lldb or the debug build is missing: skip (exit 0) and print how to get them -- not a failure.
set -u

DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$DIR/.." && pwd)"
BUILD="${1:-$ROOT/build-dbg}"
LLDB_DIR="${2:-$ROOT/.tools/wamr-lldb}"
OUT="$ROOT/build/aot"
LINE_SPEC="strwork.ts:4"          # breakpoint line (strwork.ts L4 = the for loop body)

fail() { echo "FAIL: $1"; exit 1; }
skip() { echo "SKIP: $1"; exit 0; }

command -v node >/dev/null 2>&1 || fail "node not found"

[ -x "$LLDB_DIR/bin/lldb" ] || skip "prebuilt lldb not found at $LLDB_DIR/bin/lldb -- \
Download https://github.com/bytecodealliance/wasm-micro-runtime/releases \
wamr-lldb-<ver>-x86_64-ubuntu-<os>.tar.gz and extract it into $LLDB_DIR"

# -- 1. debug-interp qzjs (skip if missing: source-level verification does not block the default flow) --
QZJS="$BUILD/qzjs"
if [ ! -x "$QZJS" ]; then
    mkdir -p "$BUILD"
    cmake -S "$ROOT" -B "$BUILD" -DQZ_WITH_WAMR=ON -DQZ_WITH_WAMR_DEBUG_INTERP=ON \
          -DQZ_BUILD_CLI=ON \
          > "$BUILD/qz-src.cfg.log" 2>&1 \
      || { cat "$BUILD/qz-src.cfg.log"; fail "cmake configure"; }
    # The executable target is qz_cli (OUTPUT_NAME qzjs); `qzjs` is a static library target.
    cmake --build "$BUILD" --target qz_cli -j"$(nproc 2>/dev/null || echo 4)" \
          > "$BUILD/qz-src.build.log" 2>&1 \
      || { tail -40 "$BUILD/qz-src.build.log"; fail "qzjs debug build"; }
fi
[ -x "$QZJS" ] || fail "qzjs debug binary not found at $QZJS"

# -- 2. compile the module under test (--debug produces DWARF) + pure wasm glue --
mkdir -p "$OUT"
node "$ROOT/src/qzvm/aot/build.js" compile "$ROOT/src/qzvm/aot/strwork.ts" strw --debug \
      > /dev/null 2>&1 || fail "compile strw"
node "$ROOT/src/qzvm/aot/build.js" glue "$OUT/strw" --main "strWork(5)" --no-aot \
      > /dev/null 2>&1 || fail "glue strw (--no-aot)"

# -- 3. start qzjs (fixed port) + lldb connects over GDB-RSP -> source-line breakpoint -> assert a hit --
PORT=$(( (RANDOM % 2000) + 20000 ))
LOG="$(mktemp)"; ERR="$(mktemp)"; LLOG="$(mktemp)"
( cd "$OUT" && QZ_WAMR_DEBUG_PORT=$PORT "$QZJS" "$OUT/strw.glue.js" ) > "$LOG" 2> "$ERR" &
QZJS_PID=$!
cleanup() { kill -9 "$QZJS_PID" 2>/dev/null; rm -f "$LOG" "$ERR" "$LLOG"; }
trap cleanup EXIT

for _ in $(seq 1 40); do
    grep -q "listening on port" "$ERR" 2>/dev/null && break
    sleep 0.25
done
grep -q "listening on port" "$ERR" || { cat "$ERR"; fail "debug server did not start"; }

LD_LIBRARY_PATH="$LLDB_DIR/lib:${LD_LIBRARY_PATH:-}" timeout 60 \
    "$LLDB_DIR/bin/lldb" \
    -o "process connect -p wasm connect://127.0.0.1:$PORT" \
    -o "b $LINE_SPEC" -o c -o "bt" -o q > "$LLOG" 2>&1
RC=$?

grep -q "stop reason = breakpoint" "$LLOG" || {
    echo "--- lldb output ---"; cat "$LLOG"
    echo "--- qzjs stdout ---"; cat "$LOG"
    fail "source-level breakpoint did not hit (rc=$RC)"; }

echo "PASS: test_wamr_debug_source (lldb 'b $LINE_SPEC' -> stop reason = breakpoint)"
grep -E "Breakpoint 1:.*address =|stop reason = breakpoint" "$LLOG"
