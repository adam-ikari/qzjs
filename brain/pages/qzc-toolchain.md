---
id: qzc-toolchain
title: "qzc TS 工具链：跨平台 wasm 与绑定机器产物"
category: decision
status: active
tags: [qzc, aot, wasm, qzjs, toolchain]
created: "2026-11-27T14:26:40"
updated: "2026-12-05T20:07:05"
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
- 薄驱动自举 spike 已验证：guest 可经新增 `qz_host.fs_read_sync`/`post_message` 同步读文件并回传 mailbox；实验代码已撤销。
- 薄自举仍需解决 guest 无 `TextEncoder/TextDecoder`/timer、loader sibling wasm 读取、初始化错误回传和 TS driver entry。
- 已发现 `qz_recv_message(-1)` 实现把无限等待改成 1ms（`wait <= 0`），与 API 文档不符；spike 后已恢复原代码，正式实现前需修复并加回归。
- 薄驱动自举设计裁决：保留独立 guest wasm 与 C 侧 wasm-merge；嵌套 driver 仅运行 retained compiler bundle。
- compiler bundle 经临时文件与同步 FS 桥读取，不嵌入 initial script；loader 的 qzc-only 行为由 `__qzcBootstrap` 门控。
- 自举实现必须先验证 nested-guest globals、17 MiB 内存预算和 trap/crash 错误通道。
- 用户更正（2026-11-30）：qzc 自举的含义是“使用 qzc 为 qzc 的逻辑加速”，即由 qzc 生成并内嵌加速 qzc 自身逻辑的 wasm；此前“薄 driver JS+wasm artifact”设计不等价于该目标，需按新含义重审。
- 可行自举边界（2026-11-30 用户确认）：用 qzc 编译 qzc 自有的 emitter/driver 逻辑为 wasm 并加速；TypeScript parser 仍作为 JS 库在 qzvm 内运行。验收必须证明加速、无 retained JS driver、输出仍为 JS+wasm 两文件。
- 硬证据（2026-11-30）：qzc 生成 wasm 在 qzjs/qzvm 中执行并不加速；20M 数值循环 wasm 14048ms，同运行时 QuickJS JS 723ms（约 19x 慢）。加速目标需要原生/AOT 执行路径，或放弃速度验收。
- 用户裁决（2026-11-30）：为达成加速验收，放宽 qzc 不使用 AOT 的旧约束；qzc 内部编译器核心可由 wamrc 编译为 AOT 并在最终 qzc 中加载。用户产物仍保持 JS+wasm 两文件，不输出 AOT。
- AOT 实测（2026-11-30）：数值负载 AOT 比解释快 26.78x，对象负载慢 7.1x，字符串慢 1.2x；qzc emitter 以 AST 对象/字符串为主，AOT 编译器核心未必能达成加速验收。
- 数据裁决（2026-11-30）：加速对象定为 wasm encoder/Module.build 的批量字节与字符串表发射；1MiB literal 中它占 compileTS 78.5–91%，base64≈0。方法是把纯数值 kernel 用 qzc 编译为 wasm、wamrc AOT、批量跨边界调用；不加速 AST/对象/字符串逻辑。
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

- time: 2026-11-30T03:00:23
  kind: decision
  summary: "记录薄驱动自举 spike 结论与 mailbox 缺陷"
  source: 2026-11-30 qzc bootstrap spike
  affects: [qzc-toolchain]

- time: 2026-11-30T03:00:23
  kind: evidence
  summary: "薄自举 spike：同步 FS 与 mailbox 桥可行；发现 qz_recv_message(-1) 1ms 等待缺陷"
  source: 2026-11-30 qzc bootstrap spike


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

- time: 2026-11-30T03:00:23
  kind: decision
  summary: "记录薄驱动自举 spike 结论与 mailbox 缺陷"
  source: 2026-11-30 qzc bootstrap spike
  affects: [qzc-toolchain]

- time: 2026-11-30T03:00:23
  kind: evidence
  summary: "薄自举 spike：同步 FS 与 mailbox 桥可行；发现 qz_recv_message(-1) 1ms 等待缺陷"
  source: 2026-11-30 qzc bootstrap spike
  affects: [qzc-toolchain]

- time: 2026-11-30T08:29:35
  kind: decision
  summary: "确定薄驱动自举的 merge、注入与门控方案"
  source: 2026-11-30 bootstrap design builder check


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

- time: 2026-11-30T03:00:23
  kind: decision
  summary: "记录薄驱动自举 spike 结论与 mailbox 缺陷"
  source: 2026-11-30 qzc bootstrap spike
  affects: [qzc-toolchain]

- time: 2026-11-30T03:00:23
  kind: evidence
  summary: "薄自举 spike：同步 FS 与 mailbox 桥可行；发现 qz_recv_message(-1) 1ms 等待缺陷"
  source: 2026-11-30 qzc bootstrap spike
  affects: [qzc-toolchain]

- time: 2026-11-30T08:29:35
  kind: decision
  summary: "确定薄驱动自举的 merge、注入与门控方案"
  source: 2026-11-30 bootstrap design builder check
  affects: [qzc-toolchain]

- time: 2026-11-30T10:51:29
  kind: decision
  summary: "更正 qzc 自举含义为用 qzc 加速 qzc 自身逻辑"
  source: 2026-11-30 user correction
  affects: [qzc-toolchain]

- time: 2026-11-30T10:51:30
  kind: reversal
  summary: "废弃薄 driver artifact 作为自举目标的解释；自举 = 用 qzc 加速 qzc 逻辑"
  source: 2026-11-30 user correction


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

- time: 2026-11-30T03:00:23
  kind: decision
  summary: "记录薄驱动自举 spike 结论与 mailbox 缺陷"
  source: 2026-11-30 qzc bootstrap spike
  affects: [qzc-toolchain]

- time: 2026-11-30T03:00:23
  kind: evidence
  summary: "薄自举 spike：同步 FS 与 mailbox 桥可行；发现 qz_recv_message(-1) 1ms 等待缺陷"
  source: 2026-11-30 qzc bootstrap spike
  affects: [qzc-toolchain]

- time: 2026-11-30T08:29:35
  kind: decision
  summary: "确定薄驱动自举的 merge、注入与门控方案"
  source: 2026-11-30 bootstrap design builder check
  affects: [qzc-toolchain]

- time: 2026-11-30T10:51:29
  kind: decision
  summary: "更正 qzc 自举含义为用 qzc 加速 qzc 自身逻辑"
  source: 2026-11-30 user correction
  affects: [qzc-toolchain]

- time: 2026-11-30T10:51:30
  kind: reversal
  summary: "废弃薄 driver artifact 作为自举目标的解释；自举 = 用 qzc 加速 qzc 逻辑"
  source: 2026-11-30 user correction
  affects: [qzc-toolchain]

- time: 2026-11-30T12:21:55
  kind: decision
  summary: "确认 qzc 自有逻辑加速的可行边界"
  source: 2026-11-30 feasibility spike and user decision
  affects: [qzc-toolchain]

- time: 2026-11-30T12:21:55
  kind: decision
  summary: "TypeScript compiler 本体不由 qzc 编译；加速 qzc-owned emitter/driver 并保留 TS parser JS"
  source: 2026-11-30 feasibility spike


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

- time: 2026-11-30T03:00:23
  kind: decision
  summary: "记录薄驱动自举 spike 结论与 mailbox 缺陷"
  source: 2026-11-30 qzc bootstrap spike
  affects: [qzc-toolchain]

- time: 2026-11-30T03:00:23
  kind: evidence
  summary: "薄自举 spike：同步 FS 与 mailbox 桥可行；发现 qz_recv_message(-1) 1ms 等待缺陷"
  source: 2026-11-30 qzc bootstrap spike
  affects: [qzc-toolchain]

- time: 2026-11-30T08:29:35
  kind: decision
  summary: "确定薄驱动自举的 merge、注入与门控方案"
  source: 2026-11-30 bootstrap design builder check
  affects: [qzc-toolchain]

- time: 2026-11-30T10:51:29
  kind: decision
  summary: "更正 qzc 自举含义为用 qzc 加速 qzc 自身逻辑"
  source: 2026-11-30 user correction
  affects: [qzc-toolchain]

- time: 2026-11-30T10:51:30
  kind: reversal
  summary: "废弃薄 driver artifact 作为自举目标的解释；自举 = 用 qzc 加速 qzc 逻辑"
  source: 2026-11-30 user correction
  affects: [qzc-toolchain]

- time: 2026-11-30T12:21:55
  kind: decision
  summary: "确认 qzc 自有逻辑加速的可行边界"
  source: 2026-11-30 feasibility spike and user decision
  affects: [qzc-toolchain]

- time: 2026-11-30T12:21:55
  kind: decision
  summary: "TypeScript compiler 本体不由 qzc 编译；加速 qzc-owned emitter/driver 并保留 TS parser JS"
  source: 2026-11-30 feasibility spike
  affects: [qzc-toolchain]

- time: 2026-11-30T13:28:18
  kind: decision
  summary: "记录 wasm 化不加速的实测证据"
  source: 2026-11-30 first-principles microbenchmark
  affects: [qzc-toolchain]

- time: 2026-11-30T13:28:18
  kind: evidence
  summary: "qzc wasm 循环比同运行时 JS 慢约 19 倍，wasm 化本身不构成加速"
  source: 2026-11-30 first-principles microbenchmark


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

- time: 2026-11-30T03:00:23
  kind: decision
  summary: "记录薄驱动自举 spike 结论与 mailbox 缺陷"
  source: 2026-11-30 qzc bootstrap spike
  affects: [qzc-toolchain]

- time: 2026-11-30T03:00:23
  kind: evidence
  summary: "薄自举 spike：同步 FS 与 mailbox 桥可行；发现 qz_recv_message(-1) 1ms 等待缺陷"
  source: 2026-11-30 qzc bootstrap spike
  affects: [qzc-toolchain]

- time: 2026-11-30T08:29:35
  kind: decision
  summary: "确定薄驱动自举的 merge、注入与门控方案"
  source: 2026-11-30 bootstrap design builder check
  affects: [qzc-toolchain]

- time: 2026-11-30T10:51:29
  kind: decision
  summary: "更正 qzc 自举含义为用 qzc 加速 qzc 自身逻辑"
  source: 2026-11-30 user correction
  affects: [qzc-toolchain]

- time: 2026-11-30T10:51:30
  kind: reversal
  summary: "废弃薄 driver artifact 作为自举目标的解释；自举 = 用 qzc 加速 qzc 逻辑"
  source: 2026-11-30 user correction
  affects: [qzc-toolchain]

- time: 2026-11-30T12:21:55
  kind: decision
  summary: "确认 qzc 自有逻辑加速的可行边界"
  source: 2026-11-30 feasibility spike and user decision
  affects: [qzc-toolchain]

- time: 2026-11-30T12:21:55
  kind: decision
  summary: "TypeScript compiler 本体不由 qzc 编译；加速 qzc-owned emitter/driver 并保留 TS parser JS"
  source: 2026-11-30 feasibility spike
  affects: [qzc-toolchain]

- time: 2026-11-30T13:28:18
  kind: decision
  summary: "记录 wasm 化不加速的实测证据"
  source: 2026-11-30 first-principles microbenchmark
  affects: [qzc-toolchain]

- time: 2026-11-30T13:28:18
  kind: evidence
  summary: "qzc wasm 循环比同运行时 JS 慢约 19 倍，wasm 化本身不构成加速"
  source: 2026-11-30 first-principles microbenchmark
  affects: [qzc-toolchain]

- time: 2026-11-30T15:57:20
  kind: decision
  summary: "允许 qzc 内部编译器核心使用 AOT 加速"
  source: 2026-11-30 user decision
  affects: [qzc-toolchain]

- time: 2026-11-30T15:57:20
  kind: reversal
  summary: "放宽 qzc 不调用 wamrc 的约束：内部编译器核心用 AOT，用户输出仍无 AOT"
  source: 2026-11-30 user decision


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

- time: 2026-11-30T03:00:23
  kind: decision
  summary: "记录薄驱动自举 spike 结论与 mailbox 缺陷"
  source: 2026-11-30 qzc bootstrap spike
  affects: [qzc-toolchain]

- time: 2026-11-30T03:00:23
  kind: evidence
  summary: "薄自举 spike：同步 FS 与 mailbox 桥可行；发现 qz_recv_message(-1) 1ms 等待缺陷"
  source: 2026-11-30 qzc bootstrap spike
  affects: [qzc-toolchain]

- time: 2026-11-30T08:29:35
  kind: decision
  summary: "确定薄驱动自举的 merge、注入与门控方案"
  source: 2026-11-30 bootstrap design builder check
  affects: [qzc-toolchain]

- time: 2026-11-30T10:51:29
  kind: decision
  summary: "更正 qzc 自举含义为用 qzc 加速 qzc 自身逻辑"
  source: 2026-11-30 user correction
  affects: [qzc-toolchain]

- time: 2026-11-30T10:51:30
  kind: reversal
  summary: "废弃薄 driver artifact 作为自举目标的解释；自举 = 用 qzc 加速 qzc 逻辑"
  source: 2026-11-30 user correction
  affects: [qzc-toolchain]

- time: 2026-11-30T12:21:55
  kind: decision
  summary: "确认 qzc 自有逻辑加速的可行边界"
  source: 2026-11-30 feasibility spike and user decision
  affects: [qzc-toolchain]

- time: 2026-11-30T12:21:55
  kind: decision
  summary: "TypeScript compiler 本体不由 qzc 编译；加速 qzc-owned emitter/driver 并保留 TS parser JS"
  source: 2026-11-30 feasibility spike
  affects: [qzc-toolchain]

- time: 2026-11-30T13:28:18
  kind: decision
  summary: "记录 wasm 化不加速的实测证据"
  source: 2026-11-30 first-principles microbenchmark
  affects: [qzc-toolchain]

- time: 2026-11-30T13:28:18
  kind: evidence
  summary: "qzc wasm 循环比同运行时 JS 慢约 19 倍，wasm 化本身不构成加速"
  source: 2026-11-30 first-principles microbenchmark
  affects: [qzc-toolchain]

- time: 2026-11-30T15:57:20
  kind: decision
  summary: "允许 qzc 内部编译器核心使用 AOT 加速"
  source: 2026-11-30 user decision
  affects: [qzc-toolchain]

- time: 2026-11-30T15:57:20
  kind: reversal
  summary: "放宽 qzc 不调用 wamrc 的约束：内部编译器核心用 AOT，用户输出仍无 AOT"
  source: 2026-11-30 user decision
  affects: [qzc-toolchain]

- time: 2026-11-30T17:45:11
  kind: decision
  summary: "记录 AOT 对不同负载的实测差异"
  source: 2026-11-30 bench_mix AOT benchmark
  affects: [qzc-toolchain]

- time: 2026-11-30T17:45:11
  kind: evidence
  summary: "AOT 仅加速数值负载；对象/字符串负载更慢，编译器核心加速仍无保证"
  source: 2026-11-30 bench_mix AOT benchmark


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

- time: 2026-11-30T03:00:23
  kind: decision
  summary: "记录薄驱动自举 spike 结论与 mailbox 缺陷"
  source: 2026-11-30 qzc bootstrap spike
  affects: [qzc-toolchain]

- time: 2026-11-30T03:00:23
  kind: evidence
  summary: "薄自举 spike：同步 FS 与 mailbox 桥可行；发现 qz_recv_message(-1) 1ms 等待缺陷"
  source: 2026-11-30 qzc bootstrap spike
  affects: [qzc-toolchain]

- time: 2026-11-30T08:29:35
  kind: decision
  summary: "确定薄驱动自举的 merge、注入与门控方案"
  source: 2026-11-30 bootstrap design builder check
  affects: [qzc-toolchain]

- time: 2026-11-30T10:51:29
  kind: decision
  summary: "更正 qzc 自举含义为用 qzc 加速 qzc 自身逻辑"
  source: 2026-11-30 user correction
  affects: [qzc-toolchain]

- time: 2026-11-30T10:51:30
  kind: reversal
  summary: "废弃薄 driver artifact 作为自举目标的解释；自举 = 用 qzc 加速 qzc 逻辑"
  source: 2026-11-30 user correction
  affects: [qzc-toolchain]

- time: 2026-11-30T12:21:55
  kind: decision
  summary: "确认 qzc 自有逻辑加速的可行边界"
  source: 2026-11-30 feasibility spike and user decision
  affects: [qzc-toolchain]

- time: 2026-11-30T12:21:55
  kind: decision
  summary: "TypeScript compiler 本体不由 qzc 编译；加速 qzc-owned emitter/driver 并保留 TS parser JS"
  source: 2026-11-30 feasibility spike
  affects: [qzc-toolchain]

- time: 2026-11-30T13:28:18
  kind: decision
  summary: "记录 wasm 化不加速的实测证据"
  source: 2026-11-30 first-principles microbenchmark
  affects: [qzc-toolchain]

- time: 2026-11-30T13:28:18
  kind: evidence
  summary: "qzc wasm 循环比同运行时 JS 慢约 19 倍，wasm 化本身不构成加速"
  source: 2026-11-30 first-principles microbenchmark
  affects: [qzc-toolchain]

- time: 2026-11-30T15:57:20
  kind: decision
  summary: "允许 qzc 内部编译器核心使用 AOT 加速"
  source: 2026-11-30 user decision
  affects: [qzc-toolchain]

- time: 2026-11-30T15:57:20
  kind: reversal
  summary: "放宽 qzc 不调用 wamrc 的约束：内部编译器核心用 AOT，用户输出仍无 AOT"
  source: 2026-11-30 user decision
  affects: [qzc-toolchain]

- time: 2026-11-30T17:45:11
  kind: decision
  summary: "记录 AOT 对不同负载的实测差异"
  source: 2026-11-30 bench_mix AOT benchmark
  affects: [qzc-toolchain]

- time: 2026-11-30T17:45:11
  kind: evidence
  summary: "AOT 仅加速数值负载；对象/字符串负载更慢，编译器核心加速仍无保证"
  source: 2026-11-30 bench_mix AOT benchmark
  affects: [qzc-toolchain]

- time: 2026-11-30T20:56:00
  kind: decision
  summary: "确定 AOT 加速对象为 wasm encoder 批量 kernel"
  source: 2026-11-30 encoder profile and AOT baselines
  affects: [qzc-toolchain]

- time: 2026-11-30T20:56:01
  kind: decision
  summary: "加速 wasm encoder：qzc→wasm→wamrc AOT，批量 kernel 调用；AST/parser 不动"
  source: 2026-11-30 encoder profile and AOT baselines
  affects: [qzc-toolchain]

- time: 2026-12-01T10:26:35
  kind: decision
  summary: "Encoder kernel is AOT-compiled at build time by qzc-bootstrap + wamrc and embedded in qzc; runtime qzc never invokes wamrc and user output remains exactly JS+wasm. Kernel exports use numeric-mode base-256 packed LEB ABI (sentinel byte), and inputs below 256 KiB skip kernel installation. Speed gate: small <=1.05x, 1MiB/17MiB >=10% faster."
  source: feat/qzc-toolchain 7fa5b86008
  affects: [qzc-toolchain]

- time: 2026-12-01T15:28:26
  kind: evidence
  summary: "qzc zod runtime unblocked: object literal methods stored as POJO fields; emitter tramp slots use guest table capacity; loader falls back to renamed $local interp bindings. zodbench p50=39ms (Node baseline 0.28-0.48ms)."
  source: 2026-12-01 zodbench qzc run
  affects: [qzc-toolchain]

- time: 2026-12-01T15:28:26
  kind: evidence
  summary: "qzc compilation of even z.boolean() exceeds the 300s driver timeout; Node compile of full zodbench is ~8s. Added QZC_TIMEOUT_MS override (default 300000, max 3600000) to measure/finish long compiles."
  source: 2026-12-01 qzc zodbool timing
  affects: [qzc-toolchain]

- time: 2026-12-02T08:07:16
  kind: evidence
  summary: "zodperf 10000 safeParse: qzc wasm p50=4081ms (0.408ms/op), qzjs JS bundle 123ms, Node 66ms; qzc 33x slower than same-runtime JS and 62x than Node (startup ~6ms). CI AOT bench(100) p50=114ms (1.14ms/op), interp 0.508ms; qzc wasm ~2.8x faster than CI AOT but ~80x slower than CI interp (cross-machine reference)."
  source: 2026-12-02 qzc wasm runtime comparison
  affects: [qzc-toolchain]

- time: 2026-12-02T11:21:42
  kind: reversal
  summary: "作废 2026-12-02 的 zodbench 4081ms / 560-interp 数据：那是宽对象方法整模块退 interp 的代码生成回归，不是 qzc 固有性能。"
  source: 2026-12-02 qzc object-method ABI fix
  affects: [qzc-toolchain]

- time: 2026-12-02T11:21:42
  kind: decision
  summary: "对象字面量方法无外部 ABI 契约：内部 closure_call/蹦床扩为 (env,a0..a3,ovf) 六参，物化 JS 回调按 lamMeta 的 n/rest 补打包；移除宽对象方法整模块 interp 降级，编译期拒绝不恢复。"
  source: 2026-12-02 qzc object-method ABI fix
  affects: [qzc-toolchain]

- time: 2026-12-02T11:21:42
  kind: evidence
  summary: "修复后 zodbench 10000 safeParse 墙钟中位 2523ms（vs qzjs JS 122ms / Node 67ms）；numWork(3000) qzc 15599ms vs qzjs JS 8345ms / Node 776ms（历史 AOT 367ms）；reWork(20000) qzc 661ms vs qzjs JS 13ms / Node 29ms。修复 guest regex 字面量 /pattern/flags 解析后 regex 结果 18000。"
  source: 2026-12-02 qzc wasm workload comparison
  affects: [qzc-toolchain]

- time: 2026-12-02T13:28:41
  kind: evidence
  summary: "CI aot-perf.yml 扩为六档：qzjs-interp / node-JS / tsc-wasm-interp / tsc-wasm-AOT / qzc-wasm-interp / qzc-wasm-AOT，共用 bench/aot-product/workloads/aotp.ts。本地同机验证 qzc AOT 可用；关键是 WebAssembly.instantiate 第三参数前必须把 wasm 字节包成 Uint8Array，否则报 qzc.meta section is missing。"
  source: 2026-12-02 CI qzc perf matrix
  affects: [qzc-toolchain]

- time: 2026-12-02T13:28:42
  kind: decision
  summary: "qzc 基准 guest 无 performance.now，Date.now 毫秒粒度不够；改用自适应重复次数（单次 <5ms 时最多放大 100 倍再除以 reps），保证 AOT 亚毫秒档位不出现 0ms。"
  source: 2026-12-02 CI qzc perf matrix
  affects: [qzc-toolchain]

- time: 2026-12-02T15:26:53
  kind: decision
  summary: "qzc driver 自动把函数体内含 JSON.parse 的顶层函数退 interp（宿主对象属性访问跨界是负优化）；JSON.stringify 不列入，否则含 console.log(JSON.stringify(...)) 的入口 main 被误退，宿主桥开销拖慢所有数值档。"
  source: 2026-12-02 qzc self-host perf optimization
  affects: [qzc-toolchain]

- time: 2026-12-02T15:26:53
  kind: evidence
  summary: "JSON.parse interp 判定后本地六档：jsonWork qzc AOT 388→138ms、qzc interp 11812→4279ms；computeWork qzc AOT 5→2ms，validation/hpack/varint/hash/policyGate 的 qzc AOT 与 tsc-wasm-AOT 基本持平。根因是此前 main 因 JSON.stringify 被误退 interp。"
  source: 2026-12-02 qzc self-host perf optimization
  affects: [qzc-toolchain]

- time: 2026-12-02T16:29:41
  kind: decision
  summary: "qzc 自举加速：构建期用 esbuild minify driver bundle，再用 qzc-bootstrap 预编译为 QuickJS bytecode 并内嵌；运行时 qz_config_t.initial_script 只注参数，driver 走 initial_bytecode，避免每次解析 11MB JS。IPC 帧上限 16MB→256MB（54MB 未 minify 字节码触发，minify 后 21MB）。"
  source: 2026-12-02 qzc bootstrap bytecode
  affects: [qzc-toolchain]

- time: 2026-12-02T16:29:41
  kind: evidence
  summary: "aotp.ts 自举编译墙钟中位：原 JS 驱动 1326ms，未 minify bytecode 980ms，minify+bytecode 902ms；Node emitter 434ms。minify 前后生成 wasm 字节完全一致；qzc 二进制 72MB→33MB，driver.bc 54MB→21MB。e2e/test_qzc_compile/test_aot 全绿。"
  source: 2026-12-02 qzc bootstrap bytecode
  affects: [qzc-toolchain]

- time: 2026-12-02T17:16:13
  kind: decision
  summary: "qzc 契约仍是 JS+wasm 两文件；loader 只可选消费同目录 sibling .aot，不生成 AOT、不调用 wamrc。AOT 加载失败 loud，不静默回退；QZC_TRACE_AOT=1 打 marker 证明真实加载。"
  source: 2026-12-02 qzc AOT productization
  affects: [qzc-toolchain]

- time: 2026-12-02T17:16:13
  kind: evidence
  summary: "基准脚本改用产品 loader；interp 档显式删除遗留 .aot（曾导致两档都走原生码）。本地六档 marker=1，computeWork qzc interp 29ms/AOT 2ms，jsonWork interp 4146ms/AOT 118ms；e2e/compile/AOT 回归全绿。"
  source: 2026-12-02 qzc AOT productization
  affects: [qzc-toolchain]

- time: 2026-12-02T22:48:34
  kind: evidence
  summary: "GitHub CI run 46901762186（ubuntu-24.04 / 4 vCPU Xeon 6975P / node 22.23.5 / wamrc 2.4.5）六档 × 8 负载全绿，AOT marker=1。qzc-wasm-AOT p50：compute 2.5ms（tsc 2.232）、validation 0.06（tsc 0.054）、mixed 2（2.217）、hpack 0.6（0.589）、varint 2（1.832）、hash 5（4.384）、policyGate 0.05（0.054）、jsonWork 81（61.999）；qzc-wasm-interp jsonWork 3037ms，AOT 快 37×。"
  source: 2026-12-02 CI aot-perf matrix
  affects: [qzc-toolchain]

- time: 2026-12-02T23:06:15
  kind: decision
  summary: "用户裁决：基于 CI run 46901762186 六档矩阵，qzc 可替代 tsc/emitter 工具链；继续优化 qzc 本身。边界记录：该结论针对 AOT 产物等价与运行时性能，compile-time 902ms vs Node 434ms、guest-in-wasm interp 的 jsonWork 仍是已知差距。"
  source: 2026-12-02 user ruling
  affects: [qzc-toolchain]

- time: 2026-12-03T01:27:17
  kind: evidence
  summary: "qzc 编译优化：interp 发射快路径（ts.transpileModule，单函数）把 benchmark main.ts 的 compileTS 从 547ms 降到 331ms，qzc 总编译 902ms→~660ms（5 次 657-666ms）；interp emit 196ms→9ms。慢路径保留：有 import/export、跨文件重名、interp 依赖非 interp 顶层声明时回退 program.emit。QZC_TRACE_TIMING=1 可输出 realm/emitPass1/pass2/merge 分段。fast/fallback/objrest/multi/interp 场景均已实际运行通过；test_qzc_ts_e2e.sh 仍在既有 objmany（4 形参对象方法）处失败，与本次改动无关。"
  source: 2026-12-03 local build-qzc-release
  affects: [qzc-toolchain]

- time: 2026-12-04T08:18:55
  kind: reversal
  summary: "作废 qzc driver 按 JSON.parse 名单整函数退 interp 的固定规则；改为算法化指令级切分：emit/split.js 用 AST 边界操作/数值操作成本比选循环体，生成 __qzc_interp_frag_N JS 片段，函数本体留 wasm，经 interp_fn_value/call_value 调用。"
  source: 2026-12-04 qzc instruction split implementation
  affects: [qzc-toolchain]

- time: 2026-12-04T08:18:55
  kind: decision
  summary: "qzc 指令级切分由 opts.interpSplit 显式启用，qzc driver 置 true；单函数当前选一个最高分安全循环体。安全约束：var/嵌套声明/return/break/continue/throw/try/await/yield/this/super/new/function/class/赋值给未知名一律拒绝；自由变量<=4且仅允许一个外层输出。test_qzc_instruction_split 覆盖 JSON、对象字面量两个边界密集循环被切、纯数值循环与嵌套作用域循环不切，输出 284。"
  source: 2026-12-04 qzc split tests
  affects: [qzc-toolchain]

- time: 2026-12-04T08:36:16
  kind: reversal
  summary: "修正上一决策：qzc 指令级切分不再限制单函数一个片段；现按成本分排序选取所有互不重叠的安全循环体，同函数可生成多个 __qzc_interp_frag_N。test_qzc_instruction_split 新增 twoLoopWork，断言 4 个片段且输出 286。"
  source: 2026-12-04 qzc multi-fragment split
  affects: [qzc-toolchain]

- time: 2026-12-04T12:25:37
  kind: decision
  summary: "qzc TS 产物中的 interp 绑定、切分片段和入口脚本改为 qzc 编译期用 qz_compile 生成 QuickJS 字节码，写入 qzc.meta 的 interpBc/entryBc；loader 调 guest qz_eval_bytecode，wasm 不再携带可执行 JS 源文本。"
  source: feat/qzc-toolchain
  affects: [qzc-toolchain]

- time: 2026-12-04T12:25:46
  kind: decision
  summary: "interp 片段切分只允许数值自由变量：字符串/对象/数组跨 wasm/JS 边界会在每次循环分配 tagged 值，几十万次后耗尽 guest 64MiB；非数值自由变量保持原函数形态。"
  source: feat/qzc-toolchain
  affects: [qzc-toolchain]

- time: 2026-12-04T18:03:05
  kind: decision
  summary: "qzc 热点选择由 interpSplit 成本模型自动完成：分配型热循环整函数退 interp，边界密集循环生成 interp 片段；bench 不再手工传 jsonWork interp 名单。"
  source: "feat/qzc-toolchain 自动热点"
  affects: [qzc-toolchain]

- time: 2026-12-04T18:03:05
  kind: evidence
  summary: "本地 qzcBench 自动模式：jsonWork/tagLoop 自动为 interp；jsonWork qzc 812-953ms（qzjs ~100ms），比 hoist 前 4.2s 快约 5x，check 1251075000 一致。"
  source: "feat/qzc-toolchain 自动热点"
  affects: [qzc-toolchain]

- time: 2026-12-04T18:18:06
  kind: decision
  summary: "qzc 热循环优化泛化：对 interp 函数中参数为标量常量的纯内建调用做循环外提（JSON.parse/JSON.stringify/String.fromCharCode/parseInt/Number.is*）；对象结果必须只读，内建全局被遮蔽或改写时跳过。"
  source: feat/qzc-toolchain builtin hoist
  affects: [qzc-toolchain]

- time: 2026-12-04T18:18:06
  kind: evidence
  summary: "泛化外提后本地 qzcBench：jsonWork qzc 825ms（qzjs 95ms，check 1251075000），较 4.2s 基线约 5x；interp 选择由 interpSplit 成本模型自动给出（jsonWork/tagLoop interp）。"
  source: feat/qzc-toolchain builtin hoist
  affects: [qzc-toolchain]

- time: 2026-12-05T00:10:20
  kind: evidence
  summary: "真实负载基准（本地 qzc JS+wasm vs qzjs）：各 1000 轮，jsonIngest 79ms vs 1.55ms、hpackIntDecode 79ms vs 0.65ms、protobufDecode 34ms vs 1.6ms、policyBatch 1.3ms vs 0.15ms；qzjs 与 qzc checksum 全部一致。qzc 仍是 wasm 解释执行，动态 JSON/字符串/字节负载显著慢于原生 qzjs；真实负载 AOT 档在 qz_destroy 触发 OOB，CI 暂只跑 wasm-interp。"
  source: feat/qzc-toolchain bench real
  affects: [qzc-toolchain]

- time: 2026-12-05T01:27:38
  kind: evidence
  summary: "分派优化（2026-12-05）：wholeInterpFunctions 对“边界密集 + 自由值非数值”的循环把整函数退 bytecode（允许嵌套声明/break/continue、放宽 boundary ratio，但仍只允许 ≤4 个自由值）。本地 1000 轮 hpackIntDecode 82→25ms、protobufDecode 39→40ms、jsonIngest 81→71ms；仍远慢于原生 qzjs。放宽到 5+ 自由值会把 policyBatch 从 1.35ms 退化到 2.8ms，已拒绝。"
  source: feat/qzc-toolchain dispatch optimization
  affects: [qzc-toolchain]

- time: 2026-12-05T08:45:38
  kind: decision
  summary: "qzc 分派新增数值字面量数组快路径：const a=[1,2,3]（无类型标注也可）识别为连续 f64 num 数组，初始化直接写入；Math.pow 在 num 模式经 qz.math_pow 发射；wholeInterpFunctions 对 funcMode 已判 num 的函数不再整函数退 bytecode。数值数组 + Math.pow 的边界循环因此留在 wasm f64 路径，而不是 interp/tagged。"
  source: feat/qzc-toolchain num-array literal
  affects: [qzc-toolchain]

- time: 2026-12-05T08:45:38
  kind: evidence
  summary: "本地 1000 轮带类型 real.ts：hpackIntDecode 26→1.4ms、protobufDecode 39→1.85ms，checksum 与 qzjs 一致；未加类型标注的同一基准仍为 interp/tagged，jsonIngest ~72ms、policyBatch ~1.35ms 未改善。剩余差距来自 guest 解释器和动态对象/字符串，不是分派阈值。"
  source: feat/qzc-toolchain num-array literal
  affects: [qzc-toolchain]

- time: 2026-12-05T09:33:51
  kind: evidence
  summary: "2026-12-05 用 wamrc 2.4.5 跑 qzc wasm AOT 档（sibling .aot，qzc 仍只输出 JS+wasm）：未标注 real.ts 1000 轮 json 1.7/hpack .85/protobuf 2.2/policy .05ms（qzjs 1.6/.65/1.5/.15）；给参数补 number 后 json 2.0/hpack .05/protobuf .05/policy .05ms。AOT 未复现先前 qz_destroy OOB；动态 JSON 仍慢于原生。"
  source: feat/qzc-toolchain AOT real bench
  affects: [qzc-toolchain]

- time: 2026-12-05T09:47:37
  kind: decision
  summary: "性能口径修正：wasm 的典型执行档是 JIT/AOT，fast-interp 只作为回退/诊断。qzc 性能主表应报 qzc wasm AOT（或启用 JIT 的运行时）对 qzjs 原生；wasm-interp 数字不得作为产品性能结论。AOT 是宿主/部署档，qzc 产物仍只要求 JS+wasm。qzjs 当前 WAMR_BUILD_JIT=0，故本地只能跑 AOT。"
  source: qzc perf methodology correction
  affects: [qzc-toolchain]

- time: 2026-12-05T10:02:40
  kind: decision
  summary: "真实负载基准统一为 TypeScript 原生语法：real.ts 带参数/返回/数组类型，qzc 直接编译；node/qzjs 基线由标准 TypeScript transpiler 生成等价 JS。删除 untyped/typed 双基准轴，AOT 为主档。CI real-workload 传 WAMRC。标准 TS + AOT 本地结果：json 1.95ms vs qzjs 1.65ms，hpack 0.05 vs 0.70，protobuf 0.05 vs 1.55，policy 0.05 vs 0.10。"
  source: feat/qzc-toolchain TS-native bench
  affects: [qzc-toolchain]

- time: 2026-12-05T10:52:53
  kind: decision
  summary: "新增 AST 有限域记忆化 pass：识别简单 for 归纳变量上的 i&mask / i%k 有限键域、循环不变 const 字符串数组、JSON.parse 结果只读不逃逸；循环前解析有限集合、循环内按索引取缓存。数组被写、结果被改/返回/传入未知调用、键域无法证明时回退。非 JSON schema 特判，适用于有限域+只读结果的纯内建调用。test_qzc_compile 增加记忆化/数组变异断言。"
  source: feat/qzc-toolchain AST finite memoization
  affects: [qzc-toolchain]

- time: 2026-12-05T10:52:53
  kind: evidence
  summary: "有限域记忆化后 TS real.ts AOT（wamrc 2.4.5，1000 轮）：json 0.20ms vs qzjs 1.70ms，hpack 0.05 vs 0.75，protobuf 0.05 vs 1.55，policy 0.05 vs 0.15；checksum 全一致。fast-interp json 5.5ms（原 77ms）。收益依赖同一小集合重复解析且结果只读。"
  source: feat/qzc-toolchain AST finite memoization
  affects: [qzc-toolchain]

- time: 2026-12-05T13:32:29
  kind: decision
  summary: "常量除数 2^k 的取模发射快路径：右操作数是 2 的幂数值字面量时，若 a 为 [0,2^31) 内整数则用 i32 掩码；a==0 直接返回以保留 -0；负数/小数/大数/NaN 回退原通用 emitRem。语义仍按 JS remainder，不改变普通取模路径。"
  source: feat/qzc-toolchain pow2 remainder
  affects: [qzc-toolchain]

- time: 2026-12-05T13:32:29
  kind: evidence
  summary: "取模快路径后 8 负载矩阵：hashBatch qzc AOT 4→2ms、wasm-interp 27→16ms，tsc AOT 3.6→1.89ms；checksum 9149957 一致。全矩阵 checksum 一致，qzc AOT 综合仍快于 qzjs。"
  source: feat/qzc-toolchain pow2 remainder bench
  affects: [qzc-toolchain]

- time: 2026-12-05T20:07:05
  kind: decision
  summary: "Review hardening: contentHash now covers the complete wasm including qzc.meta (64-zero placeholder avoids self-reference); two-file commit backs up old outputs and restores on failure; generated files honor umask; TS build/test entry points are explicit (build-qzc/test-qzc); qzc loader fdstat is 24 bytes; startup IPC writes use poll+deadline; compiler parenthesized replacement/scalarization/finite memoization/Math.pow arity fixed."
  source: review-fixes 2026-12-05
  affects: [qzc-toolchain]
