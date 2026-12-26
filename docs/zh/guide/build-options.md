---
title: 构建选项
description: qzjs CMake 选项完整参考 — QZ_WITH_* 功能开关和 QZ_BUILD_* 构建目标。
---

# 构建选项

qzjs 的 CMake 选项分为**两个独立的层级**：`QZ_WITH_*` 控制**可选功能**（构建在运行时之上的原生扩展），而 `QZ_BUILD_*` 控制构建目标（测试、示例、调试器）。libuv 是**硬依赖** — 它承载 qzjs 的内部事件循环，始终从源码构建，没有可关闭它的选项。默认值适用于功能完整的 Linux/macOS 构建。

## 功能开关（`QZ_WITH_*`）

这些开关控制 WinterTC 兼容运行时之上的可选原生扩展。

| 选项 | 默认值 | 描述 |
|--------|---------|-------------|
| `QZ_WITH_TLS` | ON | mbedTLS，用于 HTTPS。强制开启 `QZ_WITH_CRYPTO_EXT=ON`——一个没有 `crypto.subtle`（无证书哈希、无 WebCrypto 密钥派生）的 TLS 客户端不是完整的 WinterTC 运行时。关闭可完全移除 mbedTLS。 |
| `QZ_WITH_COMPRESS` | ON | miniz 压缩扩展。为 JS API 添加 gzip/zlib/deflate。 |
| `QZ_WITH_CRYPTO_EXT` | ON | `crypto.subtle` 扩展：通过 mbedTLS 提供 SHA-256/384/512、HMAC、PBKDF2、AES-GCM。可在无 TLS 的情况下使用（纯 HTTP）；`QZ_WITH_TLS` 依赖此项。关闭时，`crypto.subtle` 为 `undefined`（无 JS 回退）。 |
| `QZ_WITH_TEXTCODEC` | ON | 原生 UTF-8/Base64 辅助（`pal.nativeEncodeUtf8`/`nativeBtoa`/`nativeAtob`）。TextEncoder/TextDecoder 本身始终为原生 C 实现。 |
| `QZ_WITH_NONUTF_ENCODINGS` | ON | 在原生 TextDecoder 中启用全部 WHATWG legacy 编码（单字节、GBK/gb18030、Big5、EUC-JP、ISO-2022-JP、Shift_JIS、EUC-KR、x-user-defined）。OFF 时裁剪为 UTF-8/UTF-16。 |
| `QZ_WITH_WAMR` | ON | WAMR WebAssembly 引擎（快速解释器 + AOT）。默认 WASM 引擎。TypeScript AOT 工具链见 [AOT 编译](/zh/guide/aot)。 |
| `QZ_WITH_WASM3` | OFF | wasm3 WebAssembly 解释器（备选，更便携）。 |
| `QZ_WITH_SQLITE` | ON | 原生 SQLite 扩展（`sqlite` 全局对象）。configure 时下载官方 amalgamation（或用 `QZ_SQLITE_DIR` 指定的本地副本）；拿不到源码直接报错。 |

**注意：** `QZ_WITH_WAMR` 和 `QZ_WITH_WASM3` 互斥——两者都注册 `WebAssembly` 全局对象。

### SQLite（`QZ_WITH_SQLITE`）

| 选项 | 默认值 | 描述 |
|--------|---------|-------------|
| `QZ_SQLITE_DIR` | 空 | 含 amalgamation（`sqlite3.c`、`sqlite3.h`）的本地目录；设置后不再下载。 |
| `QZ_SQLITE_VERSION` | `3510100` | 要下载的 SQLite 版本（`3510100` = 3.51.1）。 |
| `QZ_SQLITE_URL` | `https://sqlite.org/2025/sqlite-amalgamation-<version>.zip` | 下载地址，可换成镜像或固定副本。 |

amalgamation 编成独立静态库，不套 qzjs 的 `-Werror`。

扩展提供 `sqlite.open(path)` 及 `exec`、`run`、`all`、`get`、`close`；错误是可捕获的 `SqliteError`。

## WAMR 选项

| 选项 | 默认值 | 描述 |
|--------|---------|-------------|
| `QZ_WAMR_MULTI_MODULE` | OFF | WAMR 多模块支持（PoC：把 emitter 产物与 `libqzvm.wasm` 链接）。 |
| `QZ_WITH_WAMR_DEBUG_INTERP` | OFF | WAMR 源码级 debug-interp（TCP 端口上的 GDB RSP）。强制经典解释器并关闭 Fast Interp。 |

## 构建档位（`QZ_PROFILE`）

`QZ_PROFILE` 是 `QZ_WITH_*` 各项的预设包，**只改未显式指定的项**：
`-DQZ_PROFILE=minimal -DQZ_WITH_TLS=ON` 中显式的 `TLS=ON` 赢。空值
（默认）时各项行为与历史默认逐位一致。其他取值 configure 报错。

| 档位 | 宏效果 | qzjs 尺寸（strip 后，实测） | ECMA-429 WinterTC |
|------|--------|---------------------------|-------------------|
| `standard`（与空 profile 等效） | 与历史默认相同：WAMR/TLS/COMPRESS/CRYPTO_EXT/TEXTCODEC=ON | 同默认构建 | ✅ 全量必选满足 |
| `minimal` | 同 standard 但 **TLS=OFF**（fetch 降级 http-only；ECMA-429 不含 HTTPS） | **2.45 MiB**（Release/-O3）；1.81 MiB（MinSizeRel/-Os） | ✅ 全量必选仍满足：atob/btoa、WebAssembly（WAMR）、crypto.subtle、CompressionStream 全部在 |

在**同一 build 目录**下换用不同 `QZ_PROFILE` 重新 configure 时，五个
`QZ_WITH_*` cache 项会自动重算为新档默认值（状态消息
`QZ_PROFILE changed: ...`）。显式 `-DQZ_WITH_X` 的值在换档后**不会**
保留——混用预设与显式覆盖时建议使用新的 build 目录。

## gRPC 栈（`QZ_WITH_GRPC`）

| 选项 | 默认值 | 描述 |
|------|--------|------|
| `QZ_WITH_GRPC` | ON | 把 gRPC/HTTP2 栈（h2 + HPACK + protobuf + grpc，约 3.5k 行 JS）编进 polyfill bundle。依赖 npm + esbuild + qjsc（与 polyfill rebuild 相同前提）；工具链缺失时告警并跳过。 |

## 构建目标与工具链

| 选项 | 默认值 | 描述 |
|--------|---------|-------------|
| `QZ_BUILD_TESTS` | OFF | 构建测试套件。启用 FetchContent 以获取 GoogleTest。 |
| `QZ_BUILD_EXAMPLES` | OFF | 构建 `examples/` 中的示例程序。 |
| `QZ_BUILD_CLI` | ON | 构建 `qzjs` CLI（`build/qzjs`、`build/qzjs-ctl`、`build/qzjs-rt`）与 `qzc`。 |
| `QZ_BUILD_DEBUGGER` | OFF | DAP 步进调试器。打补丁以添加断点/步进原语，并将 `src/qzvm/debugger.c` + `src/qzvm/debugger_dap.c` 编译进 `libqzjs.a`。关闭时零开销（不应用补丁，不编译源文件）。运行时通过 `QZ_DEBUG=1` 启用。详见[调试](/zh/dev/debugging)。 |
| `QZ_QZC_TS` | ON | 给 `qzc` 增加 TypeScript 到 wasm 模式。需要 Node/npm、`wamrc` 与带 WASI sysroot 的 clang；缺任何一项时 configure 只警告并构建不带 TypeScript 支持的 `qzc`，不会失败。qzc 编译 TypeScript 时调用 Binaryen `wasm-merge`。见 [TypeScript 编译](/zh/qzc/)。 |
| `QZ_QZJS_GUEST` | OFF | 构建 `qzc` 使用的无 WASI qzjs guest。 |

## 应用模型（`QZ_PROCESS_MODEL`）

| 选项 | 默认值 | 描述 |
|--------|---------|-------------|
| `QZ_PROCESS_MODEL` | ISOLATED | `ISOLATED`：宿主与主运行时跑在独立进程（默认，目标形态）。`THREAD`：单进程，每个运行时一个内部线程（回退档）。 |

## JS 栈预算（`QZ_JS_STACK_SIZE`）

| 选项 | 默认 | 描述 |
|------|------|------|
| `QZ_JS_STACK_SIZE` | 空 | QuickJS 的 JS 栈预算（字节）。空 = 引擎默认（1MB，约 1064 层递归）。需要深递归时调高（例如 Next 的渲染管线）：4MB 约 4341 层。预算必须明显小于线程栈，线程栈由 libuv 按 `RLIMIT_STACK` 决定。它只是检查上限、不预留内存，空闲线程 RSS 不变。 |

## Polyfill 内嵌方式（`QZ_POLYFILL_MODE`）

WinterTC polyfill 字节码如何内嵌，默认 `rodata`。

| 模式 | 描述 |
|------|-------------|
| `rodata` | const `.rodata` 数组（默认）。 |
| `compressed` | lz4 压缩的 `.rodata`，加载时解压到堆。 |
| `external` | 外部 `.polyfill` 文件，路径来自环境变量 `QZ_POLYFILL_FILE`；loader 拒绝 SHA-256 与构建期内嵌哈希不一致的文件。 |
| `host` | 宿主钩子 `qz_polyfill_load_custom()`。 |

## qzc TypeScript 模式（`QZ_QZC_TS`）

`QZ_QZC_TS=ON` 把可选 TypeScript 路径编进 `qzc`：导出的 `main()` 变成
JavaScript loader 和 wasm 模块。它默认开启；工具链不全时 configure 会警告并
关闭。`QZ_QZC_TS=OFF` 仍构建支持 JS 到字节码的 `qzc`。

```bash
make build-qzc
# 或者：
cmake -B build-qzc -G Ninja -DCMAKE_BUILD_TYPE=Release -DQZ_QZC_TS=ON
cmake --build build-qzc --target qz_qzc --parallel
```

构建依赖是 Node/npm、`wamrc` 和带 WASI libc 的 clang。qzc 编译 TypeScript
入口时会调用 `wasm-merge`；生成的应用只需要 qzjs。安装、环境变量与输出契约见
[TypeScript 编译](/zh/qzc/)。

## 常见配置

### 开发环境（完整调试，全部功能）

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Debug \
      -DQZ_BUILD_TESTS=ON -DQZ_WITH_TLS=ON \
      -DQZ_WITH_COMPRESS=ON -DQZ_WITH_CRYPTO_EXT=ON \
      -DQZ_WITH_TEXTCODEC=ON -DQZ_WITH_WAMR=ON
```

### 最小构建（嵌入式，无网络）

```bash
cmake -B build -DCMAKE_BUILD_TYPE=MinSizeRel \
      -DQZ_WITH_TLS=OFF -DQZ_WITH_COMPRESS=OFF \
      -DQZ_WITH_CRYPTO_EXT=OFF -DQZ_WITH_TEXTCODEC=OFF \
      -DQZ_WITH_WAMR=OFF
```

### 发布构建（生产环境，全部功能）

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release \
      -DQZ_WITH_TLS=ON -DQZ_WITH_COMPRESS=ON \
      -DQZ_WITH_CRYPTO_EXT=ON -DQZ_WITH_TEXTCODEC=ON \
      -DQZ_WITH_WAMR=ON
```

## 编译器标志

qzjs 及其所有依赖项在 `-std=c99 -Wall -Wextra -Werror` 下编译（通过 `qz_enable_warnings` 强制启用）。

### 消除未使用参数警告

引擎回调具有固定签名，可能包含未使用的参数。使用 `QZ_UNUSED(x)`：

```c
#include <quickjs.h>
#include "base/qz_types.h" /* QZ_UNUSED */

static JSValue my_callback(JSContext *ctx, JSValue this_val,
                           int argc, JSValue *argv) {
    QZ_UNUSED(this_val);  // 消除 -Wunused-parameter
    return JS_UNDEFINED;
}
```

## 输出

| 文件 | 描述 |
|------|-------------|
| `build/libqzjs.a` | 核心运行时库（静态核心 — 刻意不链接 libuv） |
| `build/libqz_full.a` | CMake 链接接口聚合库（qzjs + libuv + mbedTLS + miniz + WAMR） |
| `build/qzjs.pc` | pkg-config 文件（`pkg-config --cflags --libs qzjs` 输出完整静态链接行） |
| `build/qzjs` | 独立 CLI |
| `build/qzc/` | 编译器；`QZ_QZC_TS=ON` 时支持 TypeScript 模式 |
| `build/test/test_*` | 测试二进制文件（当 `QZ_BUILD_TESTS=ON` 时） |