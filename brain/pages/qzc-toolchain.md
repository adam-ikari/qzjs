---
id: qzc-toolchain
title: "qzc TS 工具链：跨平台 wasm 与绑定机器产物"
category: decision
status: active
tags: [qzc, aot, wasm, qzjs, toolchain]
created: "2026-11-27T14:26:40"
updated: "2026-11-29T15:37:37"
---

<!-- compiled_truth -->
# qzc TS 工具链

## 定位

`qzc` 是唯一 TS→JS+wasm 编译入口，保留旧 `JS → QuickJS 字节码` 模式。`qzc` 本体是 C 二进制，内嵌 qzvm 并创建 JS realm，在 qzvm 内运行 JS 编译驱动、`compileTS`/emitter、合并驱动、loader 生成和元数据写入；TS 管线运行时不依赖 Node。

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
- 首版 loader 从当前输出目录读取 sibling wasm；入口只调用无参 `main()`。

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

## 实现约束

- 构建期用 Node/esbuild 打包 TypeScript、emitter 和 qzc driver；qzc 二进制内嵌打包结果与 no-WASI guest。
- qzc 通过 `QZ_RT_SERVER=/proc/self/exe` 重 exec 自身为 RT server，不依赖 `qzjs-rt` sidecar。
- ISOLATED 启动帧发送期间临时使用 blocking socket，避免大体积内嵌驱动写入 socket buffer 后 `EAGAIN`；发送后恢复 libuv nonblocking 模式。
- qzjs 暴露的原生 PAL 全局名是 `__native__`；polyfill 初始化后会删除 `__native_inject__`。
- qzc 新 guest 的 `qz.log` 写 stdout；旧 `qzvm-guest` 保持 stderr。
- `qzc.meta.contentHash` 对合并后、追加 meta 前的 wasm 计算 SHA-256。

- qzc 从内嵌 guest wasm 的 table section 读取真实容量，并传给 emitter 的 `inModuleTableCap`；新增 guest C 回调改变表大小时不会覆盖 guest 最后槽。
- qzc driver 用 `qzc-chunk`/`qzc-complete` 分块发送 wasm/meta/loader，避免 16MB IPC 单帧上限。
- loader 在实例化前校验 `qzc.meta.contentHash`；哈希不匹配拒绝加载。
- `QZ_QZC_TS` 默认 OFF，`make build`/`make test` 显式开启；独立 CI job 覆盖 qzc。
- `--module-name`/`--module-version` 写入 meta，不改输出前缀。
- qzc driver 必须用 `setTimeout(..., 0)` 把编译推迟到 realm ready 之后；初始脚本同步编译受 5 秒握手窗口限制。
- wasm data 段不得展开大数组；QuickJS 函数实参上限 65535，17 MiB 字面量必须循环写段。
- qzc guest 不提供 timer；异步入口只能依赖微任务，loader 用 `qz_tick` 排空 Promise，`setTimeout` 场景不受支持。
## 命名与职责

module name、version、content hash、target 分离。module name 默认取入口源文件 basename；输出为 `<module>.js` 与 `<module>.wasm`，文件名不编码架构或哈希。qzc 只生成两文件并声明运行契约，不实现 qzjs 之外的运行环境。

相关：[[release-artifact-topology]]、[[aot-generic-compiler-target]]。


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

- time: 2026-11-28T15:34:55
  kind: decision
  summary: "确认 sibling loader 与无参 main，并记录 qzc 自宿主 RT 实现"
  source: "2026-11-28 qzc 实现与 e2e 验证"
  affects: [qzc-toolchain]

- time: 2026-11-28T15:34:55
  kind: decision
  summary: "确认 sibling wasm loader 与无参 main；qzc 自宿主 RT，避免 qzjs-rt sidecar"
  source: "2026-11-28 qzc 实现与 e2e"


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

- time: 2026-11-28T15:34:55
  kind: decision
  summary: "确认 sibling loader 与无参 main，并记录 qzc 自宿主 RT 实现"
  source: "2026-11-28 qzc 实现与 e2e 验证"
  affects: [qzc-toolchain]

- time: 2026-11-28T15:34:55
  kind: decision
  summary: "确认 sibling wasm loader 与无参 main；qzc 自宿主 RT，避免 qzjs-rt sidecar"
  source: "2026-11-28 qzc 实现与 e2e"
  affects: [qzc-toolchain]

- time: 2026-11-28T16:23:15
  kind: decision
  summary: "修正产物名并记录动态 guest table 容量契约"
  source: 2026-11-28 qzc class/async e2e
  affects: [qzc-toolchain]

- time: 2026-11-28T16:23:15
  kind: decision
  summary: "qzc 运行时读取 guest table 容量并传给 emitter，避免合并表槽碰撞"
  source: "2026-11-28 class e2e 间接调用类型不匹配根因"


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

- time: 2026-11-28T15:34:55
  kind: decision
  summary: "确认 sibling loader 与无参 main，并记录 qzc 自宿主 RT 实现"
  source: "2026-11-28 qzc 实现与 e2e 验证"
  affects: [qzc-toolchain]

- time: 2026-11-28T15:34:55
  kind: decision
  summary: "确认 sibling wasm loader 与无参 main；qzc 自宿主 RT，避免 qzjs-rt sidecar"
  source: "2026-11-28 qzc 实现与 e2e"
  affects: [qzc-toolchain]

- time: 2026-11-28T16:23:15
  kind: decision
  summary: "修正产物名并记录动态 guest table 容量契约"
  source: 2026-11-28 qzc class/async e2e
  affects: [qzc-toolchain]

- time: 2026-11-28T16:23:15
  kind: decision
  summary: "qzc 运行时读取 guest table 容量并传给 emitter，避免合并表槽碰撞"
  source: "2026-11-28 class e2e 间接调用类型不匹配根因"
  affects: [qzc-toolchain]

- time: 2026-11-28T17:30:39
  kind: decision
  summary: "记录分块 mailbox、哈希校验和可选 qzc TS 构建"
  source: "2026-11-28 qzc 审查修复"
  affects: [qzc-toolchain]

- time: 2026-11-28T17:30:39
  kind: decision
  summary: "qzc 审查修复：分块 IPC、loader 哈希校验、CTest/CI、可选 TS 构建与模块元数据"
  source: "2026-11-28 qzc 分支审查"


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

- time: 2026-11-28T15:34:55
  kind: decision
  summary: "确认 sibling loader 与无参 main，并记录 qzc 自宿主 RT 实现"
  source: "2026-11-28 qzc 实现与 e2e 验证"
  affects: [qzc-toolchain]

- time: 2026-11-28T15:34:55
  kind: decision
  summary: "确认 sibling wasm loader 与无参 main；qzc 自宿主 RT，避免 qzjs-rt sidecar"
  source: "2026-11-28 qzc 实现与 e2e"
  affects: [qzc-toolchain]

- time: 2026-11-28T16:23:15
  kind: decision
  summary: "修正产物名并记录动态 guest table 容量契约"
  source: 2026-11-28 qzc class/async e2e
  affects: [qzc-toolchain]

- time: 2026-11-28T16:23:15
  kind: decision
  summary: "qzc 运行时读取 guest table 容量并传给 emitter，避免合并表槽碰撞"
  source: "2026-11-28 class e2e 间接调用类型不匹配根因"
  affects: [qzc-toolchain]

- time: 2026-11-28T17:30:39
  kind: decision
  summary: "记录分块 mailbox、哈希校验和可选 qzc TS 构建"
  source: "2026-11-28 qzc 审查修复"
  affects: [qzc-toolchain]

- time: 2026-11-28T17:30:39
  kind: decision
  summary: "qzc 审查修复：分块 IPC、loader 哈希校验、CTest/CI、可选 TS 构建与模块元数据"
  source: "2026-11-28 qzc 分支审查"
  affects: [qzc-toolchain]

- time: 2026-11-28T19:33:32
  kind: decision
  summary: "记录大模块编译的握手与 data 段约束"
  source: "2026-11-28 17 MiB qzc 实测"
  affects: [qzc-toolchain]

- time: 2026-11-28T19:33:32
  kind: decision
  summary: "修复 17 MiB qzc：data 段避免大 spread，编译延迟到 ready 后"
  source: "2026-11-28 大模块回归"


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

- time: 2026-11-28T15:34:55
  kind: decision
  summary: "确认 sibling loader 与无参 main，并记录 qzc 自宿主 RT 实现"
  source: "2026-11-28 qzc 实现与 e2e 验证"
  affects: [qzc-toolchain]

- time: 2026-11-28T15:34:55
  kind: decision
  summary: "确认 sibling wasm loader 与无参 main；qzc 自宿主 RT，避免 qzjs-rt sidecar"
  source: "2026-11-28 qzc 实现与 e2e"
  affects: [qzc-toolchain]

- time: 2026-11-28T16:23:15
  kind: decision
  summary: "修正产物名并记录动态 guest table 容量契约"
  source: 2026-11-28 qzc class/async e2e
  affects: [qzc-toolchain]

- time: 2026-11-28T16:23:15
  kind: decision
  summary: "qzc 运行时读取 guest table 容量并传给 emitter，避免合并表槽碰撞"
  source: "2026-11-28 class e2e 间接调用类型不匹配根因"
  affects: [qzc-toolchain]

- time: 2026-11-28T17:30:39
  kind: decision
  summary: "记录分块 mailbox、哈希校验和可选 qzc TS 构建"
  source: "2026-11-28 qzc 审查修复"
  affects: [qzc-toolchain]

- time: 2026-11-28T17:30:39
  kind: decision
  summary: "qzc 审查修复：分块 IPC、loader 哈希校验、CTest/CI、可选 TS 构建与模块元数据"
  source: "2026-11-28 qzc 分支审查"
  affects: [qzc-toolchain]

- time: 2026-11-28T19:33:32
  kind: decision
  summary: "记录大模块编译的握手与 data 段约束"
  source: "2026-11-28 17 MiB qzc 实测"
  affects: [qzc-toolchain]

- time: 2026-11-28T19:33:32
  kind: decision
  summary: "修复 17 MiB qzc：data 段避免大 spread，编译延迟到 ready 后"
  source: "2026-11-28 大模块回归"
  affects: [qzc-toolchain]

- time: 2026-11-29T15:37:37
  kind: decision
  summary: "记录 qzc guest 的异步入口边界"
  source: "2026-11-29 async main 实测"
  affects: [qzc-toolchain]

- time: 2026-11-29T15:37:37
  kind: decision
  summary: "qzc 异步入口边界：微任务由 qz_tick 排空，guest 无 timer"
  source: "2026-11-29 async main 实测"
  affects: [qzc-toolchain]
