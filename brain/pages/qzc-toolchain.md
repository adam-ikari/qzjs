---
id: qzc-toolchain
title: "qzc TS 工具链：跨平台 wasm 与绑定机器产物"
category: decision
status: active
tags: [qzc, aot, wasm, qzjs, toolchain]
created: "2026-11-27T14:26:40"
updated: "2026-11-27T16:05:03"
---

<!-- compiled_truth -->
# qzc TS 工具链

## 定位

`qzc` 是唯一 TS→JS+wasm 编译入口，保留旧 `JS → QuickJS 字节码` 模式。`qzc` 本体是 C 二进制，内嵌 qzvm 并创建 JS realm，在 qzvm 内运行 JS 编译驱动、`compileTS`/emitter、合并驱动、loader 生成和元数据写入；TS 管线不依赖 Node。

**qzc 的 TS 输出恰好是两个文件：`<module>.js` 与 `<module>.wasm`。** 不生成目录、`index.json`、AOT、ELF、C、`.so` 或 bare-metal，不调用 `wamrc`、wasm2c 或 ELF C 编译器。AOT 是其他工具链范围；C/原生由文档说明使用 wasm2c 消费 qzc 生成的 wasm。

完整设计文档：`docs/superpowers/specs/2026-11-27-qzc-toolchain-design.md`（分支 `feat/qzc-toolchain`）。

## 公共管线

```text
TS → qzc 内 qzvm 运行 emitter → emitter wasm
    → 合并无 WASI 的 qzjs guest → 合并 wasm + qzc.meta
    → 生成薄 loader.js + <module>.wasm
```

qzc 负责 CLI、TS 编译、qzvm 合并、元数据、loader、模块身份、import 清单、内容哈希和构建期诊断。

## 唯一输出形态

```text
<module>.js
<module>.wasm
```

- JS 仅是薄生命周期 loader，不是业务代码，也不包含 `qzvm.js`。
- wasm 内嵌应用代码、QuickJS/qzvm 与 `qzc.meta`。
- 使用无 WASI 的 qzjs guest 变体，只保留 `qz_host.*` 或零平台 imports。
- 不生成 `.meta.json`、`.strings.json`、`.interp.js` sidecar。
- qzjs 运行期不编译 TS、不合并模块、不生成 AOT。

## qzc 非目标

- 不生成目录包或 `index.json`。
- 不生成 AOT 或调用 `wamrc`。
- 不生成 ELF、C、`.so` 或 bare-metal。
- 不调用 wasm2c 或 ELF C 编译器。
- 不单独发行除上述两文件之外的运行产物。
- 不在 loader 中使用 `qzvm.js` 作为 `qz.*` 实现。
- 不把多模块作为最终形态。
- 不探测运行时，不保证任意 qzjs/OS/CPU 可运行。

## 下游文档

- **AOT**：其他工具链消费 `<module>.wasm`，自行调用 wamrc 并保留 `qzc.meta`。
- **C/原生**：按 WABT wasm2c 文档消费 `<module>.wasm`，生成 C 后编译链接。
- **ELF / bare-metal**：由下游宿主负责。

## qzc / qzjs 复用

共用 qzvm C 源码、无 WASI guest 构建目标、`qzc.meta` 格式、生命周期导出 ABI、`qz_host.*` 签名、loader 模板和测试 corpus。qzc 只生成 JS+wasm；qzjs 运行期加载执行。

## 命名与职责

module name、version、content hash、target 分离。module name 默认取入口源文件 basename；输出为 `<module>.js` 与 `<module>.wasm`，文件名不编码架构或哈希。qzc 只生成两文件并声明运行契约，不实现 qzjs 之外的运行环境。

## 待确认

- loader 如何定位 sibling wasm：首版接受从输出目录运行，还是先为 qzjs 增加通用 script-path 能力。
- 入口首版是否只支持无参 `main()`。

相关：[[release-artifact-topology]]、[[aot-generic-compiler-target]]。


## Timeline

- time: 2026-11-27T14:23:22
  kind: decision
  summary: "Created this page: qzc TS 工具链：跨平台 wasm 与绑定机器产物"
  source: "2026-11-27 qzc 工具链设计讨论"
  affects: [qzc-toolchain]

- time: 2026-11-27T14:23:23
  kind: decision
  summary: "汇总 qzc 工具链已定架构、产物契约、职责边界与待确认项"
  source: "用户 2026-11-27 系列裁决"
  affects: [qzc-toolchain]

- time: 2026-11-27T15:51:44
  kind: decision
  summary: "qzc 改为 C 二进制内嵌 qzvm 执行 JS 编译管线，不依赖 Node"
  source: "用户裁决 2026-11-27：qzc 内部使用 qzvm"
  affects: [qzc-toolchain]

- time: 2026-11-27T15:57:32
  kind: decision
  summary: "qzc 只生成 wasm；C/原生与 AOT/包/ELF 移交下游文档和工具"
  source: "用户裁决 2026-11-27：qzc 只生成 wasm，C 使用 wasm2c"
  affects: [qzc-toolchain]

- time: 2026-11-27T15:59:22
  kind: decision
  summary: "qzc 唯一 TS 产物改为 qzjs 目录包"
  source: "用户优先插话 2026-11-27：需要目录包且只有这一种格式"
  affects: [qzc-toolchain]

- time: 2026-11-27T16:03:19
  kind: decision
  summary: "qzc 最终输出改为 JS + wasm 两文件，无目录和 AOT"
  source: "用户优先纠正 2026-11-27：生成 JS 和 wasm，不是目录形式"


## Timeline

- time: 2026-11-27T14:26:40
  kind: decision
  summary: "Created this page: qzc TS 工具链：跨平台 wasm 与绑定机器产物"
  source: "2026-11-27 qzc 工具链设计讨论"
  affects: [qzc-toolchain]

- time: 2026-11-27T14:26:40
  kind: decision
  summary: "汇总 qzc 工具链已定架构、产物契约、职责边界与待确认项"
  source: "用户 2026-11-27 系列裁决"
  affects: [qzc-toolchain]

- time: 2026-11-27T15:51:49
  kind: decision
  summary: "同步 qzc 内嵌 qzvm 决策"
  source: "用户裁决 2026-11-27：qzc 内部使用 qzvm"
  affects: [qzc-toolchain]

- time: 2026-11-27T15:57:44
  kind: decision
  summary: "同步 qzc 只生成 wasm 决策"
  source: "用户裁决 2026-11-27"
  affects: [qzc-toolchain]

- time: 2026-11-27T16:05:03
  kind: decision
  summary: "同步 qzc JS+wasm 两文件契约"
  source: "用户优先纠正 2026-11-27"
  affects: [qzc-toolchain]
