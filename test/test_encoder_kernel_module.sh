#!/usr/bin/env bash
set -euo pipefail
root=$(CDPATH='' cd -- "$(dirname "$0")/.." && pwd)
build=${1:-"$root/build-qzc-release"}
qzc="$build/qzc"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
# Large literal exercises the AOT kernel activation path.
python3 - "$work/main.ts" <<'PY'
import sys
path = sys.argv[1]
text = 'export const v = "' + 'x' * (300 * 1024) + '";\nexport function main(): void { console.log(v.length); }\n'
open(path, 'w').write(text)
PY
QZC_TRACE_KERNEL=1 "$qzc" "$work/main.ts" -o "$work/out" >"$work/out.log" 2>"$work/err.log" || {
    # Without Binaryen (wasm-merge) qzc cannot merge the guest/emitter modules:
    # cannot verify locally, so SKIP explicitly with a reason; not a failure
    # (CTest recognizes it via SKIP_REGULAR_EXPRESSION).
    if grep -q 'wasm-merge not found' "$work/err.log"; then
        echo 'SKIP: wasm-merge is required for the AOT kernel module test (install Binaryen or set WASM_MERGE)'
        exit 0
    fi
    cat "$work/err.log" >&2
    exit 1
}
grep -q 'encoder kernel AOT active' "$work/err.log"
test -f "$work/out.js"
test -f "$work/out.wasm"
test "$(find "$work" -maxdepth 1 -type f \( -name 'out.js' -o -name 'out.wasm' \) | wc -l)" -eq 2
echo 'PASS: qzc emits exactly JS and wasm with integrated encoder kernel'
