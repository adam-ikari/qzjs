---
id: qzc-toolchain
title: "qzc TS 工具链：跨平台 wasm 与绑定机器产物"
category: decision
status: active
tags: [qzc, aot, wasm, qzjs, toolchain]
created: "2026-11-27T14:26:40"
updated: "2026-11-27T15:51:49"
---

<!-- compiled_truth -->
# qzc TS 工具链

## 定位

`qzc` 是唯一 TS 工具链入口，保留旧 `JS → QuickJS 字节码` 模式。`qzc` 本体是 C 二进制，内嵌 qzvm 并创建 JS realm，在 qzvm 内运行 JS 编译驱动、`compileTS`/emitter、合并驱动和打包逻辑；TS 管线不依赖 Node。`wamrc`、`wasm-merge` 和 ELF 所需 C 编译器仍作为外部原生工具调用。`build.js` 不再是用户入口，迁移完成后删除。qzjs 是引擎，不是 app；产物统一称 module/program package。

完整设计文档：`docs/superpowers/specs/2026-11-27-qzc-toolchain-design.md`（分支 `feat/qzc-toolchain`）。

## 公共管线

```text
TS → emitter wasm → 合并 libqzvm guest → 合并 wasm + qzc.meta
                                            ├─→ 独立 .wasm
                                            ├─→ AOT → qzjs 目录包 / ELF
                                            └─→ wasm2c（后续）
```

emitter 是 qzc 内部编译阶段；qzc 负责唯一 CLI、工具发现、诊断、目标选择和产物校验。

## 两大类产物

1. **跨平台分发产物**：内嵌 qzvm 的单文件 wasm。外部依赖只有 wasm imports；qzc 不捆绑或保证运行时，使用者自行提供兼容 import 环境。
2. **绑定运行机器产物**：qzjs AOT 目录包或 ELF。AOT 不是公开的独立产物，只作为包/ELF 内部载荷。

不生成独立 `.aot` 输出，不生成元数据 sidecar，不把多模块作为最终形态，不生成 ELF + wasm + WAMR 解释器组合。

## 独立 wasm

- 包含模块代码、QuickJS/qzvm、`qzc.meta`、生命周期导出和 imports。
- 面向纯 wasm 引擎时使用 WASI guest 变体，导入所需 `wasi_snapshot_preview1` 子集与 `qz_host.*`。
- 不包含 WAMR、loader、qzjs、polyfill 或宿主实现。
- imports 名称、签名或语义不兼容时实例化失败；qzc 不补实现，不静默回退 JS。

## qzjs 目录包

```text
<module>.qza/
├── index.json
├── loader.js
├── <module>.wasm
└── <module>.aot
```

- JS + wasm，但 `loader.js` 仅是薄生命周期 bootstrap。
- 使用无 WASI 的 qzjs guest 变体，只保留 `qz_host.*` 或零平台 imports。
- 不包含 `qzvm.js`、`glue.js`、`.interp.js` 或元数据 sidecar。
- AOT 优先，失败回退包内 wasm；回退仍是 wasm/qzvm，不是外层 JS shim。
- qzjs 运行期不编译 TS、不合并模块、不生成 AOT。

## ELF

- 内嵌 AOT + WAMR runtime + native main + 最小 WASI/`qz_host` 宿主。
- 不携带 wasm 解释执行回退；AOT 或初始化失败直接非零退出。
- 产物绑定目标架构/ABI，不保证任意机器可运行。

## qzc / qzjs 复用

共用 qzvm C 源码、guest 构建目标、WAMR 版本/配置、`qzc.meta` 格式、生命周期导出 ABI、`qz_host.*`/WASI 签名和测试 corpus。qzc 在构建期运行 `wamrc`；qzjs 在运行期只加载 AOT/wasm。

## 职责边界

qzc 只负责构建、声明 imports/target/entry、校验与构建期诊断；不探测运行时，不提供缺失的 WASI/`qz_host`，不保证任意 qzjs/OS/CPU 可运行。guest 变体由显式目标选择，不自动探测本机环境。

## 命名

module name、version、content hash、target 分离。module name 默认取入口源文件 basename；文件名只用于存储，不编码形态、架构或哈希。

## 待确认

- 入口首版是否只支持无参 `main()`。
- loader 首版是否接受从包目录运行，还是先为 qzjs 增加通用 script-path 能力。
- ELF 是否复用 WASI guest 变体。
- wasm2c 是否明确留到首版之后。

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
