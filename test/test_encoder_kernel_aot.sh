#!/usr/bin/env bash
set -euo pipefail
root=$(CDPATH='' cd -- "$(dirname "$0")/.." && pwd)
build=${1:-"$root/build-qzc-release"}
cmake --build "$build" --target qz_qzc --parallel 4
resource="$build/qzc_resources.c"
test -f "$resource"
# Without wasm-merge (Binaryen) the encoder kernel is not built and the
# resource file has no kernel section: cannot verify locally, so SKIP
# explicitly with a reason (CTest recognizes it via SKIP_REGULAR_EXPRESSION).
if ! grep -q 'const uint8_t qzc_encoder_kernel_wasm\[\]' "$resource"; then
    echo 'SKIP: wasm-merge is required to build the encoder kernel (install Binaryen or set WASM_MERGE)'
    exit 0
fi
grep -q 'const size_t qzc_encoder_kernel_wasm_len' "$resource"
grep -q 'const uint8_t qzc_encoder_kernel_aot\[\]' "$resource"
grep -q 'const size_t qzc_encoder_kernel_aot_len' "$resource"
echo 'PASS: qzc embeds encoder kernel wasm and AOT resources'
