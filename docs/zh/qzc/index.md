---
title: TypeScript 编译为 Wasm
description: 用 qzc 把 TypeScript 入口编译成 JavaScript loader 和 wasm；产物在 qzjs 上运行，不需要 Node.js。
---

# TypeScript 编译为 Wasm

`qzc` 按模式决定产物。不带标志时，`.ts` 输入生成 loader 加 wasm，其它输入生成
QuickJS 字节码；`--wasm` 与 `--bytecode` 可显式选择：

| 输入 | 默认产物 | 运行方式 |
|------|----------|----------|
| TypeScript（`app.ts`） | `<prefix>.js` 与 `<prefix>.wasm` | 在输出目录运行 `qzjs app.js` |
| JavaScript（`app.js`） | 一个 QuickJS 字节码文件（`app.bc`） | `qzjs --bytecode app.bc` |
| 任意输入 + `--wasm` | `<prefix>.js` 与 `<prefix>.wasm` | 在输出目录运行 `qzjs app.js` |
| 任意输入 + `--bytecode` | 一个 QuickJS 字节码文件 | `qzjs --bytecode app.bc` |

`--bytecode` 会先擦除 TypeScript 类型（单文件转译）。产物是单个全局脚本，
因此会去掉 `export` 修饰，并拒绝值导入与再导出（`import type` 会被擦除）——
多文件程序请先打包，或改用 `--wasm`。`--wasm` 也接受普通 JavaScript（按 TypeScript 解析），但没有类型标注
的代码大多留在 tagged 解释路径，加速有限。

本页讲 TypeScript 模式；字节码模式见[字节码编译](/zh/guide/bytecode)。

## qzc 产出什么

TypeScript 入口会生成两个文件：

```text
dist/
├── hello.js      # loader；读取同目录 wasm
└── hello.wasm    # 应用 + qzjs 运行时 + qzc.meta
```

`hello.js` 从运行目录读取 `hello.wasm`。wasm 内含编译后的应用、qzjs 运行时和
`qzc.meta` custom section。

AOT、C、ELF、共享库等产物需要用下游工具链生成。wasm 最多导入 `qz_host.*`，任何提供这些
imports 并驱动其生命周期导出的宿主都能运行它：`qzjs` 是参考宿主，生成的 loader 面向 qzjs。

::: warning 运行契约
wasm 导入 `qz_host.*`，不是 WASI 模块。请用生成的 `qzjs` loader 运行，它提供这些 imports。
:::

## 构建带 TypeScript 支持的 qzc

字节码编译默认构建。TypeScript 模式是可选功能，因为需要额外工具：

```bash
make build-qzc
```

这会以 `-DQZ_QZC_TS=ON` 配置。Node.js 和 `wamrc` 只在构建 qzc 时使用。qzc
编译 TypeScript 入口时会调用 `wasm-merge`，因此编译应用时该程序必须可用。生成的应用运行时只需要 qzjs。

| 依赖 | 用途 | 覆盖方式 |
|------|------|----------|
| Node.js + npm | 打包编译器驱动与 WinterTC 运行时源 | 无 |
| `wamrc` | 在构建期 AOT 编译 qzc 内部 encoder kernel | `WAMRC=/path/to/wamrc` |
| Binaryen `wasm-merge` | qzc 编译入口时合并应用 wasm 与 qzjs guest | `WASM_MERGE=/path/to/wasm-merge`；CMake 也会查 `$EMSDK/upstream/bin` |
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

`make build-qzc` 还会构建完整运行时与 CLI。普通 `make build` 仍然产出只支持字节码的 `qzc`。

## 编译与运行

创建 `hello.ts`：

```ts
export function main(): void {
    console.log("Hello from TypeScript");
}
```

编译：

```bash
build/qzc/ hello.ts -o dist/hello
```

从输出目录运行 loader：

```bash
cd dist
../build/qzjs hello.js
```

输出：

```text
Hello from TypeScript
```

loader 从当前目录查找 `<name>.wasm`。请把 `.js` 与 `.wasm` 放在一起，并从该目录运行 `qzjs`。wasm 文件名已编入 loader；只改一个文件名会导致加载失败。

## 入口约定

入口是导出的 `main` 函数，不带参数，可以返回 `void` 或 `Promise`：

```ts
export async function main(): Promise<void> {
    await Promise.resolve();
    console.log("async main");
}
```

`qzc` 只自动调用 `main`。其他导出可供编译后的应用使用，但不是命令行入口。

相对导入从入口文件解析，并纳入编译图：

```ts
// src/main.ts
import { greet } from "./greet";

export function main(): void {
    console.log(greet("world"));
}
```

qzjs 提供 [JS API 参考](/zh/js-api/) 中的 WinterTC 全局。`require`、`process`、
`Buffer` 和 Node 内置模块不可用。

## 选项与元数据

```text
qzc <input> [-o <output>] [--wasm | --bytecode] [--module-name <name>] [--module-version <version>]
```

| 选项 | 含义 |
|------|------|
| `-o <prefix>` | 输出前缀。`-o dist/hello` 写 `dist/hello.js` 与 `dist/hello.wasm`；结尾的 `.js` 或 `.wasm` 会被去掉。字节码模式下是输出文件路径。 |
| `--wasm` | 不论输入扩展名，编译为 `<prefix>.js` + `<prefix>.wasm`。 |
| `--bytecode` | 不论输入扩展名，编译为 QuickJS 字节码（TypeScript 先擦除类型）。 |
| `--module-name <name>` | 把模块身份写进 `qzc.meta`，不改变输出前缀。 |
| `--module-version <version>` | 把模块版本写进 `qzc.meta`，不改变输出前缀。 |

不传 `-o` 时，wasm 模式把入口路径去掉 `.ts` 作为前缀（`main.ts` 变为 `main.js` 和 `main.wasm`）；字节码模式写 `<input>.bc`（`main.ts` 变为 `main.bc`）。缺少的父目录会自动创建。

wasm 带 `qzc.meta` custom section，记录入口名、模块身份、import 列表和
SHA-256 内容哈希。loader 在实例化前校验哈希；需要修改时用 `qzc` 重新编译，
不要编辑生成的 wasm。

### 环境变量

| 变量 | 默认值 | 作用 |
|------|--------|------|
| `QZC_TIMEOUT_MS` | `300000` | 编译器驱动超时（毫秒），最大 `3600000`。 |
| `QZC_MERGE_TIMEOUT_MS` | `300000` | `wasm-merge` 超时（毫秒）。 |
| `WASM_MERGE` | 构建时探测 | qzc 使用的 `wasm-merge` 可执行文件。 |
| `QZC_TRACE_TIMING` | 未设置 | 把编译阶段耗时打到 stderr。 |

入口文件很大时可放宽超时：

```bash
QZC_TIMEOUT_MS=900000 build/qzc/ large.ts -o dist/large
```

## AOT、C 与原生输出

`qzc` 不生成 AOT（`wamrc`）、C、ELF、共享库或原生启动器。这些由下游工具链生成。

如果同目录已有 `<name>.aot`，生成的 loader 会交给 qzjs 运行时使用。`qzc`
不创建该文件；没有它时，loader 直接运行 wasm。要从 TypeScript 构建 AOT 文件，请使用
[AOT 工具链](/zh/guide/aot)。

C 或原生集成可以用 `wasm2c` 等工具消费 wasm，或嵌入 qzjs C API。`qzc` 产物的受支持运行器是 qzjs。

## 故障排查

构建和编译失败详见[常见问题排查](/zh/guide/troubleshooting)。常见情况：

- `qzc: wasm-merge not found`：安装 Binaryen 或设置 `WASM_MERGE`。
- `TS entry function 'main' was not emitted`：导出无参 `main`。
- `content hash mismatch`：wasm 在编译后被修改；重新编译。
- `qzc: compiler driver timed out`：调大 `QZC_TIMEOUT_MS`。

## 另见

- [独立 CLI](/zh/guide/cli)：运行 JavaScript、字节码和生成的 loader
- [字节码编译](/zh/guide/bytecode)：JavaScript 字节码模式
- [AOT 编译](/zh/guide/aot)：把 TypeScript 编译成原生 AOT 文件
- [构建](/zh/guide/building)：构建选项与工具链依赖
