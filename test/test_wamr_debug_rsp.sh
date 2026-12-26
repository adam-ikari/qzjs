#!/bin/bash
# WAMR debug-interp (GDB RSP) end-to-end e2e -- DWARF address convention guard.
#
# The WAMR source-level debug channel (QZ_WITH_WAMR_DEBUG_INTERP) was previously only hand-checked in /tmp,
# never committed and never run in CI: a change to ext_wamr.c wiring / RSP frames / the DWARF address
# convention went unnoticed. This script pins the whole chain: configure a debug build -> compile strw
# (--debug) -> load a pure .wasm (--no-aot; WAMR refuses AOT instances) -> take line addresses from the
# DWARF line table -> bare RSP client breakpoints -> assert reason:breakpoint hits.
#
# Address convention (what this test guards): WAMR PC = wasm file absolute offset | (WasmObj<<62);
# the DWARF address is relative to the start of the code section payload -> breakpoint address = DWARF
# line address + code section payload file offset. The two must agree, or the breakpoint never hits.
#
# Usage: bash test/test_wamr_debug_rsp.sh [build-dir]
# Deps: cmake + C toolchain + node + llvm-dwarfdump (or dwarfdump) + python3
set -u

DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$DIR/.." && pwd)"
BUILD="${1:-$ROOT/build-dbg}"
OUT="$ROOT/build/aot"

fail() { echo "FAIL: $1"; exit 1; }

command -v node >/dev/null 2>&1 || fail "node not found"
command -v python3 >/dev/null 2>&1 || fail "python3 not found"
# Detect llvm-dwarfdump: distributions often ship versioned names (llvm-dwarfdump-18 etc.), and the unversioned one is often missing.
DWARFDUMP=""
for c in llvm-dwarfdump llvm-dwarfdump-14 llvm-dwarfdump-15 llvm-dwarfdump-16 \
         llvm-dwarfdump-17 llvm-dwarfdump-18 llvm-dwarfdump-19 dwarfdump; do
    if command -v "$c" >/dev/null 2>&1; then DWARFDUMP="$c"; break; fi
done
[ -n "$DWARFDUMP" ] || fail "llvm-dwarfdump not found (install llvm / llvm-N-tools)"

# -- 1. configure + build the debug-interp qzjs --
mkdir -p "$BUILD"
cmake -S "$ROOT" -B "$BUILD" -DQZ_WITH_WAMR=ON -DQZ_WITH_WAMR_DEBUG_INTERP=ON \
      -DQZ_BUILD_CLI=ON \
      > "$BUILD/qz-dbg.cfg.log" 2>&1 \
  || { cat "$BUILD/qz-dbg.cfg.log"; fail "cmake configure"; }
# The executable target is qz_cli (OUTPUT_NAME qzjs) -- `qzjs` is the static library target, not an executable.
cmake --build "$BUILD" --target qz_cli -j"$(nproc 2>/dev/null || echo 4)" \
      > "$BUILD/qz-dbg.build.log" 2>&1 \
  || { tail -40 "$BUILD/qz-dbg.build.log"; fail "qzjs debug build"; }
QZJS="$BUILD/qzjs"
[ -x "$QZJS" ] || QZJS="$(find "$BUILD" -maxdepth 3 -type f -name qzjs -perm -u+x -print -quit)"
[ -n "$QZJS" ] && [ -x "$QZJS" ] || fail "qzjs binary not found in $BUILD"
echo "qzjs: $QZJS"

# -- 2. compile the module under test (--debug emits DWARF), produce pure wasm glue --
mkdir -p "$OUT"
node "$ROOT/src/qzvm/aot/build.js" compile "$ROOT/src/qzvm/aot/strwork.ts" strw --debug \
      > /dev/null 2>&1 || fail "compile strw"
node "$ROOT/src/qzvm/aot/build.js" glue "$OUT/strw" --main "strWork(5)" --no-aot \
      > /dev/null 2>&1 || fail "glue strw (--no-aot)"
[ -f "$OUT/strw.wasm" ] || fail "strw.wasm not produced"
grep -q 'readFileBinary("strw.wasm")' "$OUT/strw.glue.js" || fail "glue not wasm-only"
grep -q 'strw.aot' "$OUT/strw.glue.js" && fail "glue still references .aot"

# -- 3. take all line addresses from the DWARF line table, compute the code section payload file offset (breakpoint address = line address + base) --
# Output "base line-address...": the base comes first, hence FIRST/REST (read only captures the rest in the last
# variable, so a multi-token value cannot go in a non-final position).
read -r FIRST REST < <(python3 - "$OUT/strw.wasm" "$DWARFDUMP" <<'PY'
import re, subprocess, sys
wasm, dump = sys.argv[1], sys.argv[2]
# code section payload file offset (the base of the DWARF address convention)
d = open(wasm, "rb").read()
def uleb(p):
    v = s = 0
    while True:
        b = d[p]; p += 1; v |= (b & 0x7f) << s; s += 7
        if not b & 0x80: return v, p
i, code = 8, None
while i < len(d):
    sid = d[i]; i += 1; ln, i = uleb(i); ps = i
    if sid == 10: code = ps
    i = ps + ln
# all non end_sequence line addresses of the line table (DWARF line addresses). Take all: the first line address
# may precede WAMR's entry pause PC (addresses already passed do not hit a breakpoint) -- see the breakpoint notes below.
out = subprocess.run([dump, "--debug-line", wasm], capture_output=True, text=True).stdout
rows = [int(m.group(1), 16) for m in re.finditer(r"^(0x[0-9a-fA-F]+)\s+\d+", out, re.M)]
if code is None or not rows:
    sys.exit("no code section or no line rows")
print(hex(code), " ".join(hex(a + code) for a in rows))
PY
) || fail "extract DWARF line addresses"
CODE_BASE="$FIRST"; ALL_ADDRS="$REST"
[ -n "$ALL_ADDRS" ] || fail "no DWARF line addresses"

# The initial pause (reason:trace) has already advanced past the entry, so line addresses before that PC
# never hit -- hence set breakpoints on every line address; any hit proves the "DWARF address + code base =
# absolute file offset" convention holds.
ARGS=()
for a in $ALL_ADDRS; do ARGS+=( "$(printf '0x%x' $((a + (1 << 62))))" ); done

# -- 4. start qzjs (auto port) -> bare RSP breakpoints -> assert a hit --
LOG="$(mktemp)"; ERR="$(mktemp)"
( cd "$OUT" && QZ_WAMR_DEBUG_PORT=0 "$QZJS" "$OUT/strw.glue.js" ) > "$LOG" 2> "$ERR" &
QZJS_PID=$!
cleanup() { kill -9 "$QZJS_PID" 2>/dev/null; rm -f "$LOG" "$ERR"; }
trap cleanup EXIT

PORT=""
for _ in $(seq 1 40); do
    PORT="$(sed -n 's/.*listening on port \([0-9]*\).*/\1/p' "$ERR" | head -1)"
    [ -n "$PORT" ] && break
    sleep 0.25
done
[ -n "$PORT" ] || { cat "$ERR"; fail "debug server did not start"; }
echo "debug port: $PORT"

python3 "$DIR/wamr-debug-e2e/rsp_break.py" "$PORT" "${ARGS[@]}" \
  || { echo "--- qzjs stdout ---"; cat "$LOG"; echo "--- stderr ---"; cat "$ERR"; fail "breakpoint not hit"; }

echo "PASS: test_wamr_debug_rsp (${#ARGS[@]} DWARF line addr(s) + code base $CODE_BASE -> hit)"
