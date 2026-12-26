# Heap hard limit (qz_config_t.memory_limit) cross-process e2e -- runs
# test/mem_limit_e2e.c on a real ISOLATED build.
#
# Fills the gap the static gate cannot: config_propagation_check.py only verifies
# the field *name* appears on both sides (rt_host.c assembling argv, rt_main.c
# restoring it) and cannot catch "argv built but child never parsed it" or "parsed
# but never stored in config". This e2e makes value-level assertions across the
# real process boundary:
#   - memory_limit=64MiB -> a 256MiB ArrayBuffer must fail with out of memory
#   - no limit -> the same expression must succeed (negative control: the positive
#     case's failure is really caused by the limit)
#
# Third drift guard: this script asserts the *exact* error string "out of memory"
# (engine JS_ThrowOutOfMemory -> JS_ThrowInternalError). If upstream rewords it,
# this must turn red here rather than become an assertion that can never match.
#
# Usage: bash test/test_mem_limit_e2e.sh <path-to-qzjs>
set -u
AM="${1:-./build/qzjs}"
BUILD_DIR="$(cd "$(dirname "$AM")" && pwd)"
BIN="$BUILD_DIR/mem_limit_e2e"

fail() { echo "FAIL: $1"; [ -n "${2:-}" ] && { echo "--- got:"; echo "$2"; }; exit 1; }

[ -x "$BIN" ] || fail "mem_limit_e2e not built at '$BIN' (needs an ISOLATED + QZ_BUILD_TESTS=OFF build)"
[ -x "$BUILD_DIR/qzjs-rt" ] || fail "missing qzjs-rt ($BUILD_DIR) -- not an ISOLATED build?"

# Drift guard: the engine error string the assertions depend on must really exist in the engine source.
grep -q 'JS_ThrowInternalError(ctx, "out of memory")' deps/quickjs-ng/quickjs.c \
  || fail "engine no longer uses the 'out of memory' string -- this e2e's assertions have drifted from the engine"

OUT="$(cd "$BUILD_DIR" && QZ_RT_SERVER="$BUILD_DIR/qzjs-rt" timeout 120 ./mem_limit_e2e 2>&1)"; RC=$?
[ $RC -eq 0 ] || fail "mem_limit_e2e (positive case + negative control)" "$OUT"
echo "$OUT" | grep -q "takes effect across the ISOLATED process boundary" || fail "missing cross-process effect assertion" "$OUT"
echo "$OUT"
