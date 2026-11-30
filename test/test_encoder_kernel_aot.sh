#!/usr/bin/env bash
set -euo pipefail
root=$(CDPATH='' cd -- "$(dirname "$0")/.." && pwd)
build=${1:-"$root/build-qzc-release"}
cmake --build "$build" --target qz_qzc --parallel 4
resource="$build/qzc_resources.c"
test -f "$resource"
grep -q 'const uint8_t qzc_encoder_kernel_wasm\[\]' "$resource"
grep -q 'const size_t qzc_encoder_kernel_wasm_len' "$resource"
grep -q 'const uint8_t qzc_encoder_kernel_aot\[\]' "$resource"
grep -q 'const size_t qzc_encoder_kernel_aot_len' "$resource"
echo 'PASS: qzc embeds encoder kernel wasm and AOT resources'
