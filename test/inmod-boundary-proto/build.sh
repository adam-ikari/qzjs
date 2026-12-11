#!/bin/sh
# in-module 跨界 ABI 原型一键验证（对应 IN_MODULE_DESIGN.md §10）
#
# 依赖：wat2wasm (wabt)、cc、项目 build/deps/wamr/libiwasm.a
# 用法：sh test/inmod-boundary-proto/build.sh [bench_N]
set -e
here=$(dirname "$0")
root=$(cd "$here/../../../.." && pwd)

INC="-I$root/deps/wamr/core/iwasm/include \
     -I$root/deps/wamr/core/shared/platform/include \
     -I$root/deps/wamr/core/shared/utils \
     -I$root/deps/wamr/core/shared/mem-alloc \
     -I$root/deps/wamr/core/config"
WAMR="$root/build/deps/wamr/libiwasm.a"

# 生成物不进源码树：.wat/.c 源码在 $here，产物写 $root/build/inmod-abi-proto（OUT 可覆盖）。
out=${OUT:-"$root/build/inmod-abi-proto"}
mkdir -p "$out"
cd "$out"

echo "########## A. 同步 + 回流写回（§10.3 / §10.4 骨架） ##########"
wat2wasm "$here/guest.wat" -o guest.wasm
wasm-validate guest.wasm
cc "$here/host.c" -o host $INC "$WAMR" -lpthread -lm
./host guest.wasm

echo
echo "########## B. 异步回流（§10.4 import 拉模型） ##########"
printf 'async payload from file\n' > guest.txt
wat2wasm "$here/guest_async.wat" -o guest_async.wasm
wasm-validate guest_async.wasm
cc "$here/host_async.c" -o host_async $INC "$WAMR" -lpthread -lm
./host_async guest_async.wasm

echo
echo "########## C. 跨界税 bench（§10 性能） ##########"
wat2wasm "$here/bench3.wat" -o bench3.wasm
wasm-validate bench3.wasm
cc -O2 "$here/host_bench3.c" -o host_bench3 $INC "$WAMR" -lpthread -lm
./host_bench3 bench3.wasm "${1:-2000000}"
