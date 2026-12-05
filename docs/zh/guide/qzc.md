---
title: TypeScript 编译为 Wasm
description: 用 qzc 把 TypeScript 编译成薄 JavaScript loader 加自包含 WebAssembly 模块，运行时不需要 Node.js。
---

# TypeScript 编译为 Wasm

`qzc` 是 qzjs 的独立编译器，有两种模式：

| 输入 | 产物 | 运行方式 |
|------|------|----------|
| JavaScript（`app.js`） | 一个 QuickJS 字节码文件（`app.bc`） | `qzjs --bytecode app.bc` |
| TypeScript（`app.ts`） | 恰好 `<prefix>.js` + `<prefix>.wasm` | 在输出目录运行 `qzjs app.js` |

本页讲 TypeScript 模式；JavaScript 字节码模式见[字节码编译](/zh/guide/bytecode)。

## qzc 产出什么

TypeScript 入口会生成：

```text
dist/
├── hello.js      # 薄 loader；读取同目录 wasm
└── hello.wasm    # 应用 + qzjs VM + qzc.meta
```

没有目录包、JSON sidecar、AOT、C 文件、ELF 或共享库。wasm 内嵌 qzjs
运行时，因此产物是自包含的：loader 只负责提供 `qz_host.*` imports 并启动模块。

::: warning 运行契约
该 wasm 不是 WASI 模块，也不是给任意 wasm 宿主直接启动的。它导入 qzjs
宿主表面，由 `qzjs` loader 运行。`qzc` 不生成原生代码、C 或 ELF。
:::

## 构建带 TypeScript 支持的 qzc

默认构建包含字节码编译器；TypeScript 模式是可选功能，因为它在**构建期**
需要额外工具链：

```bash
make build-qzc
```

这会以 `-DQZ_QZC_TS=ON` 配置。依赖只在构建期需要；生成的 `qzc` 和应用在
运行时都不需要 Node.js、`wamrc` 或 `wasm-merge`。

| 依赖 | 用途 | 覆盖方式 |
|------|------|----------|
| Node.js + npm | 打包编译器驱动与 WinterTC 运行时源 | — |
| `wamrc` | 在构建期 AOT 编译 qzc 内部 encoder kernel | `WAMRC=/path/to/wamrc` |
| Binaryen `wasm-merge` | 合并应用 wasm 与 qzjs guest | `WASM_MERGE=/path/to/wasm-merge`；CMake 也会查 `$EMSDK/upstream/bin` |
| `clang`、`lld`、WASI libc | 构建无 WASI 的 qzjs guest | `WASI_SYSROOT=/path/to/wasi-sysroot` |

先安装 JavaScript 依赖：

```bash
npm ci --prefix src/polyfill
npm ci --prefix src/qzvm/aot
```

等价的直接 CMake 配置：

```bash
cmake -B build-qzc -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DQZ_QZC_TS=ON
cmake --build build-qzc --target qz_qzc --parallel
```

`make build-qzc` 还会构建完整运行时与 CLI。普通 `make build` 不受影响，
仍然产出只支持字节码的 `qzc`。

## 编译与运行

创建 `hello.ts`：

```ts
export function main(): void {
    console.log("Hello from TypeScript");
}
```

编译：

```bash
build/qzc hello.ts -o dist/hello
```

**在输出目录**运行 loader：

```bash
cd dist
../build/qzjs hello.js
```

输出：

```text
Hello from TypeScript
```

loader 按文件名读取同目录的 wasm；请保持生成的 `.js` 与 `.wasm` 在一起，
并从包含两者的目录运行。wasm 文件名编译进了 loader，只改其中一个名字会破坏这对产物。

## 入口约定

入口是导出的 `main` 函数，必须不带参数；可以返回 `void` 或 `Promise`：

```ts
export async function main(): Promise<void> {
    await Promise.resolve();
    console.log("async main");
}
```

只有 `main` 会被自动调用。其他导出可供应用使用，但不是命令行入口。

相对导入从入口文件解析，并纳入编译图：

```ts
// src/main.ts
import { greet } from "./greet";

export function main(): void {
    console.log(greet("world"));
}
```

运行时是 qzjs，不是 Node.js：没有 `require`、`process`、`Buffer`，也不能导入
Node 内置模块。请使用 [JS API 参考](/zh/js-api/) 中的 WinterTC 全局。

## 选项与元数据

```text
qzc <in.ts> [-o <prefix>] [--module-name <name>] [--module-version <version>]
```

| 选项 | 含义 |
|------|------|
| `-o <prefix>` | 输出前缀。`-o dist/hello` 写 `dist/hello.js` 与 `dist/hello.wasm`；结尾的 `.js` 或 `.wasm` 会被去掉。 |
| `--module-name <name>` | 把模块身份写进 `qzc.meta`，不改变输出前缀。 |
| `--module-version <version>` | 把模块版本写进 `qzc.meta`，不改变输出前缀。 |

不传 `-o` 时，用入口路径去掉 `.ts` 作为前缀（`main.ts` → `main.js` /
`main.wasm`）。缺少的父目录会自动创建。

生成的 wasm 带 `qzc.meta` custom section，记录入口名、模块身份、import 列表
和 SHA-256 内容哈希。loader 在实例化前校验哈希。不要手工修改或 patch 生成的
wasm；需要变更时重新用 `qzc` 编译。

### 环境变量

| 变量 | 默认值 | 作用 |
|------|--------|------|
| `QZC_TIMEOUT_MS` | `300000` | 编译器驱动超时（毫秒），最大 `3600000`。 |
| `QZC_MERGE_TIMEOUT_MS` | `300000` | `wasm-merge` 超时（毫秒）。 |
| `WASM_MERGE` | 构建时探测 | qzc 使用的 `wasm-merge` 可执行文件。 |
| `QZC_TRACE_TIMING` | 未设置 | 把编译阶段耗时打到 stderr。 |

入口特别大时可以放宽超时：

```bash
QZC_TIMEOUT_MS=900000 build/qzc large.ts -o dist/large
```

## AOT、C 与原生输出

`qzc` 刻意**不**生成 AOT（`wamrc`）、C、ELF、共享库或原生启动器。这些属于
独立的下游工具链。

如果你自己用 `wamrc` 生成同目录的 `<name>.aot`，生成的 loader 会识别它，
让 qzjs 运行时使用 AOT 载荷；`qzc` 从不创建该文件。没有它时，同一个 loader
直接运行 wasm。

C 或原生集成请用你自己的 wasm 工具链（例如 `wasm2c`）消费 wasm，或嵌入
qzjs C API。`qzc` 支持的运行器是 qzjs 运行时。

## 故障排查

构建和编译失败详见[常见问题排查](/zh/guide/troubleshooting)。常见情况：

- `qzc: wasm-merge not found` —— 安装 Binaryen 或设置 `WASM_MERGE`。
- `TS entry function 'main' was not emitted` —— 导出无参 `main`。
- `content hash mismatch` —— wasm 在编译后被修改；重新编译。
- `qzc: compiler driver timed out` —— 调大 `QZC_TIMEOUT_MS`。

## 另见

- [独立 CLI](/zh/guide/cli) —— 运行 JavaScript、字节码和生成的 loader
- [字节码编译](/zh/guide/bytecode) —— JavaScript 字节码模式
- [构建](/zh/guide/building) —— 完整构建选项与工具链依赖
