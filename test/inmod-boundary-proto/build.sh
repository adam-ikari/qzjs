#!/bin/sh
# one-shot verification of the in-module cross-boundary ABI prototype (see IN_MODULE_DESIGN.md section 10)
#
# Requires: wat2wasm (wabt), cc, the project's build/deps/wamr/libiwasm.a
# Usage: sh test/inmod-boundary-proto/build.sh [bench_N]
set -e
here=$(dirname "$0")
root=$(cd "$here/../../../.." && pwd)

INC="-I$root/deps/wamr/core/iwasm/include \
     -I$root/deps/wamr/core/shared/platform/include \
     -I$root/deps/wamr/core/shared/utils \
     -I$root/deps/wamr/core/shared/mem-alloc \
     -I$root/deps/wamr/core/config"
WAMR="$root/build/deps/wamr/libiwasm.a"

# Outputs never go into the source tree: .wat/.c sources live in $here, artifacts go to $root/build/inmod-abi-proto (OUT overrides).
out=${OUT:-"$root/build/inmod-abi-proto"}
mkdir -p "$out"
cd "$out"

echo "########## A. sync + reflow write-back (section 10.3 / 10.4 skeleton) ##########"
wat2wasm "$here/guest.wat" -o guest.wasm
wasm-validate guest.wasm
cc "$here/host.c" -o host $INC "$WAMR" -lpthread -lm
./host guest.wasm

echo
echo "########## B. async reflow (section 10.4 import-pull model) ##########"
printf 'async payload from file\n' > guest.txt
wat2wasm "$here/guest_async.wat" -o guest_async.wasm
wasm-validate guest_async.wasm
cc "$here/host_async.c" -o host_async $INC "$WAMR" -lpthread -lm
./host_async guest_async.wasm

echo
echo "########## C. cross-boundary tax bench (section 10 performance) ##########"
wat2wasm "$here/bench3.wat" -o bench3.wasm
wasm-validate bench3.wasm
cc -O2 "$here/host_bench3.c" -o host_bench3 $INC "$WAMR" -lpthread -lm
./host_bench3 bench3.wasm "${1:-2000000}"
