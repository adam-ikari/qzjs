---
id: qzjs-qzvm-wasm-node-boundary
title: "qzjs / qzvm / wasm / node-polyfill 边界"
category: decision
status: active
tags: [qzjs, qzvm, wasm, node-compat, boundary]
created: "2026-12-24T12:54:04"
updated: "2026-12-28T00:17:43"
---

<!-- compiled_truth -->
# qzjs / qzvm / wasm / node-polyfill 边界（2026-12-24）

SSOT：`docs/architecture/qzvm-qzjs-layering.md`（中英文，§0/§3.2/§3.4/§3.5/§4/§6）。要点：

## qzjs（完整运行时）
- 包含：宿主 C 层（libuv、IO 原语、控制面、进程编排、bridge）、WinterTC polyfill 注入与 bundle、Web API 扩展内容（`src/ext/*`）、native 形态的 wasm 引擎后端。
- 不包含：Node API（`process`/`require`/`Buffer` 等）、node-polyfill、应用业务逻辑。

## qzvm（VM 库）
- 包含：QuickJS-ng 引擎、realm/eval/compile/tick、`qz.*` 原语、调试核 `debugger.c`、扩展注册机制、引擎 patches、native 形态的 wasm 引擎绑定（`ext_wamr`/`ext_wasm3`）。
- 硬约束：零 libuv；可独立使用；GC 确定性。
- 共享标准编码例外：`src/ext/qz_text_encoding.c` + `qz_text_encoding_tables.h` 是唯一进入 guest 的 `src/ext` 代码（纯 QuickJS + libc，无宿主 IO、无 libuv、无 polyfill JS）；两个 guest 都编译它并调用 `qz_text_encoding_init(ctx)` 安装 `TextEncoder`/`TextDecoder`。

## wasm 三义（不得混用）
1. WebAssembly 引擎/API：native qzjs 的 `ext_wamr`/`ext_wasm3` 注册 `WebAssembly` 全局；in-module guest 不含。
2. qzvm 的 wasm 构建形态：`libqzvm.wasm`（WASI guest）与 `libqzvm-qzjs.wasm`（no-WASI，只 import `qz_host.*`）；guest 源集 = `context.c`/`vm_core.c`/`ext_lifecycle.c`/`guest_entry.c` + `../ext/qz_text_encoding.c`（no-WASI 另加 `guest_qzjs_host.c`）；不含 wasm 引擎、polyfill、node-compat、`debugger.c`/`debugger_dap.c`。
3. AOT 编译器产物：`src/qzvm/aot/emitter.js` 的通用 TS→wasm（`qzc` 产出 JS + wasm）；不绑定 qzjs/qzvm，imports 由所在宿主兑现；DWARF 调试属编译器/工具链契约。

## node-polyfill（Node 兼容层 / node-compat）
- 可选、可替换的消费者；种子实现 `examples/node-compat/index.ts`；契约 `docs/dev/node-compat.md`。
- 不进 qzjs 内核（`src/host`/`src/io`/`src/control`/`src/ext`）、不进 `src/polyfill` WinterTC bundle、不进 `src/qzvm` 或 `libqzvm*.wasm` guest、不是 AOT 目标。
- 只用 qzjs 公开 JS API（`globalThis.qzjs` 的 `fs`/`storage`/`http2`/`evalScript`/`asyncContext`、WinterTC 全局、`Worker`、timer、W3C fs）；不得依赖内部 `__native__`/PAL 或内部头文件；不加 C 代码；不加载 `.node`/N-API。
- **已知偏差**：`examples/node-compat/index.ts` 当前仍直接读取 `g.__native__`（`pid`/`ppid`/`execPath`/`kill`/`getuid`/`getgid`/`cwd`、`os.*` 宿主事实、`memoryUsage`/`cpuUsage`/`resourceUsage`、`writeStdout`/`writeStderr`、`execSync`）。待相关能力公开到 `qzjs` JS API 后移除；不得把 `__native__` 升格为公开契约。

证据：`docs/architecture/qzvm-qzjs-layering.md`；`src/qzvm/CMakeLists.txt`（guest 源集与 `QZ_WITH_WAMR=0`）；`src/host/ctx_orchestrate.c`（`__native__` 注入注释：仅扩展初始化钩子）；`examples/node-compat/index.ts`（`__native__` 读取点）。


## Timeline

- time: 2026-12-24T12:54:04
  kind: decision
  summary: "Created this page: qzjs / qzvm / wasm / node-polyfill 边界"
  source: "2026-12-24 边界梳理；核对 docs/architecture/qzvm-qzjs-layering.md、src/qzvm/CMakeLists.txt、examples/node-compat/index.ts"
  affects: [qzjs-qzvm-wasm-node-boundary]

- time: 2026-12-24T12:54:05
  kind: decision
  summary: "明确 qzjs/qzvm/wasm/node-polyfill 四者边界并登记 node-compat 对 __native__ 的已知越界"
  source: "2026-12-24 边界梳理；docs/architecture/qzvm-qzjs-layering.md + 源码核对"
  affects: [qzjs-qzvm-wasm-node-boundary]

- time: 2026-12-24T12:54:05
  kind: decision
  summary: "制定 qzjs / qzvm / wasm / node-polyfill 边界：wasm 三义、guest 源集、共享编码例外、node-compat 仅公开 JS API；记录 __native__ 越界为待修"
  source: "2026-12-24 边界梳理"
  affects: [qzjs-qzvm-wasm-node-boundary, qzvm-qzjs-layering, node-compat-layer, aot-glossary]

- time: 2026-12-27T01:04:01
  kind: decision
  summary: "移除 globalThis.__native__/__native_inject__ 的永久暴露：pal 对象存 qz_ctx_t 内部字段，扩展走内部访问函数；CLI/qzc 改用公开 qzjs.evalScript/qzjs.fs；测试构建仅白盒注入。node-compat 改为纯 JS 虚拟进程表，无 shell，child_process 未知命令返回 127。"
  source: "2026-12-24 实现"
  affects: [qzjs-qzvm-wasm-node-boundary, node-compat-layer, strict-mode-sandbox]

- time: 2026-12-27T22:23:20
  kind: decision
  summary: "出站消息由 C 层标记 source(runtime/crash/script) + context(main/worker, worker_id)，通过 qz_recv_message_ex 暴露；JSON 载荷与 qz_recv_message 契约不变；ISOLATED 复用 MESSAGE 信封 corr 槽位传递元数据。"
  source: "2026-12-24 实现"
  affects: [qzjs-qzvm-wasm-node-boundary]

- time: 2026-12-28T00:17:43
  kind: decision
  summary: "内部 __qz_* 机制移入 pal 对象上的内部命名空间（不挂 globalThis）；C 侧经 qz_ctx_get_internal_obj/fn 访问，worker boot 经临时内部注入；测试构建以访问器白盒镜像；__qz_sqlite_id 一并移入；__qz_async_context__ 保留为引擎传播槽。"
  source: "2026-12-24 收口实现"
  affects: [qzjs-qzvm-wasm-node-boundary]
