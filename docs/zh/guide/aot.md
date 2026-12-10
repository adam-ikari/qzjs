---
title: AOT 编译
description: 用 wamrc 把计算密集的 TypeScript 编译成 WebAssembly 与原生 AOT 产物，再由 qzjs 运行。
---

# AOT 编译

::: warning 实验性功能
AOT 是针对计算密集 TypeScript 的定向优化，不是解释器的通用替代品。带 async/generator 语义的代码留在解释器路径。采用前请用你自己的负载实测。
:::

`build.js` 把 TypeScript 入口编译成 WebAssembly，第二步可用 `wamrc` 再把它转成原生 AOT 文件。生成的 `glue.js` loader 在 qzjs 上运行结果。

本页讲独立的 AOT 工具链。如果你只需要 wasm 模块加 loader，见 [TypeScript 编译为 Wasm](/zh/qzc/)——`qzc` 不生成 AOT 文件。

## 什么时候用 AOT

下表是 CI AOT 性能矩阵（run `48344978439`，2026-12-10，ubuntu-latest，WAMR + wamrc 2.4.5，p50 毫秒；越小越好）。复现方法见 [性能基准](/zh/guide/benchmarking)，最新结果见 brain `aot-perf-memory-baseline`。

| 负载（N） | AOT（qzjs） | 解释器（qzjs） |
|------|------------|----------------|
| `computeWork(200000)` | 2.5 ms | 20.06 ms |
| `jsonWork(50000)` | 0.14 ms | 100.686 ms |
| `validationWork(20000)` | 0.06 ms | 6.687 ms |
| `mixedWork(200000)` | 2.5 ms | 19.927 ms |
| `hpackIntBatch(200000)` | 0.55 ms | 42.556 ms |
| `varintBatch(200000)` | 2.261 ms | 49.653 ms |
| `hashBatch(200000)` | 2.5 ms | 12.312 ms |
| `policyGate(20000)` | 0.06 ms | 3.146 ms |

本轮所有负载 AOT 都快于解释器。AOT 不占优的函数仍应留在解释器（见 [`--interp`](#让函数留在解释器)）。

## 前置条件

- Node.js 和 npm——编译驱动在构建期使用。
- `wamrc`——WAMR AOT 编译器，先查 `WAMRC`，再查 `PATH`。
- 以 WAMR 构建的 qzjs（`QZ_WITH_WAMR=ON`，默认开启）。

先安装 JavaScript 依赖：

```bash
npm ci --prefix src/qzvm/aot
```

## 编译与运行

```bash
# TypeScript -> wasm -> 原生 AOT -> glue loader
node src/qzvm/aot/build.js build src.ts myapp

# 产物默认写入 build/aot/；可用 AOT_OUT_DIR 覆盖
cd build/aot
qzjs myapp.glue.js
```

可选的 `[name]` 参数用来指定输出前缀。构建还支持 `--main "fn(a); fn2(b)"` 声明入口调用，以及 `--mem <MiB>` 调整线性内存大小。

只编译、不经过 `wamrc`：

```bash
node src/qzvm/aot/build.js compile src.ts myapp
```

这会写出 `.wasm`、`.wat`、`.strings.json` 和 `.meta.json`。`.wat` 是可读的反汇编，供检查使用；工具直接产出二进制 wasm，`.wat` 不在编译链路里。

## 产物文件

```text
build/aot/
├── myapp.glue.js   # loader；读取同目录的 wasm 与 aot 文件
├── myapp.wasm      # 编译后的应用
└── myapp.aot       # 原生 AOT 产物，绑定宿主架构
```

三个文件要放在一起，loader 从自身所在目录读取它们。`.aot` 是绑定单一架构的原生产物——在目标机上编译，或为目标机交叉编译。

### 交叉编译

`wamrc` 可为 32 位目标生成 `.aot`，把它的选项透传给构建命令：

```bash
node src/qzvm/aot/build.js build src.ts myapp --target armv7 --target-abi gnueabihf
node src/qzvm/aot/build.js build src.ts myapp --target riscv32 --target-abi ilp32d
node src/qzvm/aot/build.js build src.ts myapp --target i386 --target-abi gnu
```

数值表示在 32 位与 64 位宿主上一致，大于 2^31 的整数不会丢值。

## 让函数留在解释器

用 `--interp` 把指定函数从 wasm 摘出去，交回 qzjs 解释器：

```bash
node src/qzvm/aot/build.js build src.ts myapp --interp formatName,buildReport
```

调用方仍在 wasm，只有列出的函数在解释器运行。适合字符串密集或副作用密集、AOT 无收益的函数。`compile` 子命令也接受该选项，并会多写出 `<name>.interp.js`。

## 调试

- `--debug` 生成 wasm name section，反汇编会显示函数名与局部变量名，而不是数字编号。
- 带 `--debug` 时还会写入 DWARF 段，供支持 DWARF 的调试器做源码级断点。
- `--no-aot` 让 loader 只加载 `.wasm`。当调试器无法挂到 AOT 实例时使用。

## 限制

- AOT 使用专用 emitter 实现的 TypeScript 子集，不是完整 TypeScript。请检查编译输出里的诊断信息，确认没有不支持的构造。
- 堆的静态部分没有垃圾回收。默认线性内存 40 MiB；长跑分配可用 `--mem <MiB>` 调大。
- 数值用 IEEE-754 double 表示，整数精度 53 位。
- async 与 generator 代码不做 AOT 编译。
- `.aot` 绑定架构，`.wasm` 不绑定。

## 另见

- [TypeScript 编译为 Wasm](/zh/qzc/)：`qzc` 的两文件产物与运行契约
- [字节码编译](/zh/guide/bytecode)：JavaScript 字节码模式
- [性能基准](/zh/guide/benchmarking)：当前 CI 性能数字
