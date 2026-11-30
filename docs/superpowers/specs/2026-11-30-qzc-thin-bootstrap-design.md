# qzc 薄驱动自举设计

> **SUPERSEDED (2026-11-30):** user redefined bootstrap as accelerating qzc's own compiler logic with qzc. See `2026-11-30-qzc-compiler-core-acceleration-design.md`.

日期：2026-11-30

## 意图与边界

让 qzc0 编译一个极薄的 TypeScript driver entry，生成 `qzc-driver.js + qzc-driver.wasm`；qzc1 内嵌并执行这份产物，而不再直接执行预打包的 JS driver。

qzc1 仍保留同一份 TypeScript/emitter JS compiler bundle 和 C 宿主。本设计不是完整编译器自举，不编译 C，也不移除 Node/esbuild 构建依赖。

## 目标

- qzc1 的编译驱动入口是 qzc0 生成的 JS+wasm artifact。
- 最终 `qzc main.ts -o dist/main` 仍恰好生成 `dist/main.js` 和 `dist/main.wasm`。
- 驱动 artifact 只导入 `qz_host.*`，不引入 WASI。
- 复用现有 `qzc-chunk` / `qzc-complete` / `qzc-error` mailbox 协议。
- 保留普通 TS、多文件 import、async/generator、大模块与 metadata/hash 行为。

## 非目标

- 用 qzc 编译 TypeScript 编译器或 emitter 本身。
- 用 qzc 编译 qzc C 宿主。
- 移除 compiler JS bundle。
- 优化 zodbench 等大型库的编译速度。
- 改变 qzc 的公共输出形态或运行时兼容契约。

## 现状与约束

- `scripts/qzc_bundle.js` 把 `qzc_driver.js`、TypeScript、emitter 和 Node shim 打成约 10.9 MB IIFE。
- qzc C 当前把该 IIFE 作为 `initial_script`，在 qzvm 内同步执行编译。
- qzc loader 从 sibling wasm 读取应用 artifact，并在 guest 内执行 `meta.interpJs`/入口。
- guest 只有异步 `fs_read/drain`，没有同步文件读取和 guest→外层 mailbox 回传。
- guest 没有 `TextEncoder/TextDecoder` 和 timer。
- `qz_recv_message(-1)` 的文档语义是无限等待，但当前实现把 `wait=-1` 改成 1ms；正式实现必须修复并加回归。

## 已考虑的方案

### A. 两阶段生成驱动 artifact（采用）

qzc0 编译薄 TS entry，qzc1 内嵌生成的 loader+wasm，并保留 compiler bundle。guest 增加同步 FS 与 mailbox 两个 `qz_host` 能力。

优点：真实使用 qzc0 的 JS+wasm 产物；改动集中在 driver、guest bridge、loader 和资源构建；公共输出不变。

代价：增加一级构建和嵌套 guest 运行时；需要处理临时 wasm、编码器和错误回传。

### B. 只提取生成 artifact 的 interpJs（否决）

qzc1 仍在外层 realm 执行 JS，只读取 qzc0 生成的 meta/interpJs。

否决原因：没有真正执行生成的 driver wasm，不满足自举边界。

### C. 完整 compiler bundle 自举（否决）

把 TypeScript/emitter bundle 也交给 qzc 编译。

否决原因：规模远超薄驱动目标，且当前明确保留 compiler JS bundle。

## 架构

```text
build stage 0:
  qzc-driver.js bundle + no-WASI guest
    -> qzc-bootstrap (C host, current JS driver)

build stage 1:
  qzc-bootstrap qzc_bootstrap.ts
    -> qzc-driver.js (thin loader)
    -> qzc-driver.wasm (self-contained app + guest + meta)

build stage 2:
  generated loader JS + driver wasm + compiler bundle + original guest wasm
    -> qzc (final C host)

runtime:
  qzc final C host
    -> qzvm initial_script = generated loader
    -> generated driver wasm runs the retained compiler bundle
    -> compiler bundle compiles the user TS entry
    -> qzc-chunk/qzc-complete -> existing C mailbox

User-output compilation still uses the final C host's existing
wasm-merge and embedded qzc_guest_wasm. The generated driver wasm is the
driver artifact, not a reusable merge input.
```

## 组件设计

### 1. 薄 TS driver entry

新增 `src/qzvm/aot/qzc_bootstrap.ts`，职责仅限：

- 读取注入的 `__qzcBootstrap`（argv/cwd/tableCap/compilerPath）。
- 通过 `__qzcReadFileSync(compilerPath)` 读取 compiler bundle。
- `eval(compilerJs)`，调用暴露的 `globalThis.__qzcBuildQzc`。
- 全局 shim 至少覆盖 `Buffer`、`process`、`__dirname`、`__filename` 和最小 UTF-8 `TextEncoder/TextDecoder`；`console` 由 guest 提供。
- 不提供 timer；编译器 bundle 的 deferral 依赖由不设置 `__qzcArgv` 来规避。
- 将结果按现有 chunk 协议发送。
- 捕获异常并发送 `qzc-error`。

最小全局清单在进入实现计划前由一次 guest smoke 验证；若发现缺失，先收敛 bundle 入口而不是扩大 realm API。

driver 不做模块解析、编译、wasm merge 或文件输出；这些仍由 retained compiler bundle 完成。

`qzc_driver.js` 增加稳定的 guest 入口 `globalThis.__qzcBuildQzc = buildQzc`，供薄 driver 调用。原 JS driver 的自动执行路径保留给 qzc-bootstrap。

### 2. guest host bridge

在 `guest_entry.c` 增加两个 `qz_host` import：

- `fs_read_sync(path_ptr, path_len, out_ptr, out_cap) -> i32`
- `post_message(json_ptr, json_len) -> i32`

guest JS helpers：

- `__qzcReadFileSync(path: string): string`
- `__qzcPostMessage(jsonText: string): void`

约束：

- 只传 linear-memory `ptr+len`，不传 JSValue。
- `post_message` 只接受 JSON 文本；driver 先 `JSON.stringify`。
- 新 import 仍属 `qz_host`，不得引入 `wasi_snapshot_preview1`。
- `qzc.meta.imports` 与 guest contract 测试补两项。

### 3. loader bridge 与注入

`qzc_loader_source.js`：

- 新增 qzc-only 行为均以 `globalThis.__qzcBootstrap` 存在为门控。
- `qzHost.fs_read_sync` 直接调用外层 `globalThis.__native__.fsReadSync`，UTF-8 编码后写入 guest memory。
- `qzHost.post_message` 解码 JSON，调用外层 `globalThis.postMessage`。
- `__QZC_WASM_NAME__` 覆盖仅在 qzc-only 模式下生效。
- 仅在 qzc-only 模式下，把 `__qzcBootstrap` 和 `__qzcCwd` 注入 guest。
- 普通用户 loader 保持 sibling wasm、shared string table、入口调用和 qz_destroy 的原有路径。
- qzc-only loader 初始化失败时发送 `qzc-error`，避免 C 宿主无限等待。

### 4. compiler bundle 注入

qzc1 C 资源除生成 loader/driver wasm 外，继续内嵌 compiler bundle；原有独立 `qzc_guest_wasm` 也保留，用于用户产物的 C 侧 merge 和 table cap 提取。

运行时 C 前缀设置：

- `__qzcArgv`
- `__qzcCwd`
- `__qzcTableCap`
- `__qzcBootstrap = { argv, cwd, tableCap, compilerPath }`

compiler bundle 不嵌入 initial script 的 JS 字符串；qzc1 把它写入临时文件，driver 用 `__qzcReadFileSync(compilerPath)` 读取后 eval。这样避免约 10.9 MB 字符串在启动帧和 guest 内重复驻留。

loader 把 `__qzcBootstrap` 和 `__qzcCwd` 注入 guest。薄 driver 在其中安装 FS shim 并 eval compiler bundle。不得在 guest 设置 `__qzcArgv`，否则 retained bundle 会自动重复执行。

内存预算是强制验收项：driver 必须能在嵌套 guest 内完成 17 MiB 大模块 fixture。实现计划包含一次专门的 memory/table smoke；若默认 qzc0 codegen 预算不足，回退方案是把 compiler bundle 拆成可逐段读取的模块，而不是扩大启动帧。

### 5. 临时 driver wasm

qzc1 在每次编译前创建临时文件，写入内嵌 driver wasm，并设置 `__QZC_WASM_NAME__` 为绝对路径。loader 完成或失败后，qzc C 在 `qz_destroy` 后删除临时文件。

不在 initial script 中嵌入大段 wasm base64，避免扩大启动帧和重复内存。

### 6. mailbox 无限等待修复

修复 `qz_recv_message_inner`：仅当 `wait == 0` 时刷新为 1ms；`wait == -1` 必须保持无限等待。

增加行为测试：无消息时 `qz_recv_message(..., -1)` 不返回；投递消息后返回该消息。测试必须在独立线程投递，避免阻塞测试主线程。

## 构建集成

### Stage 0：qzc-bootstrap

- 现有 C qzc 目标改名/复制为 `qz_qzc_bootstrap`，输出 `qzc-bootstrap`。
- 继续使用当前 JS driver bundle + no-WASI guest 资源。
- 只有 `QZ_QZC_TS=ON` 时构建。

### Stage 1：生成 driver artifact

- 新增 custom command：运行 `qzc-bootstrap src/qzvm/aot/qzc_bootstrap.ts -o <build>/qzc-driver`。
- 输出 `<build>/qzc-driver.js` 和 `<build>/qzc-driver.wasm`。
- 依赖 `qzc_bootstrap.ts`、loader 模板、qzc-bootstrap 可执行文件和 compiler bundle。

### Stage 2：最终 qzc

- 最终 `qz_qzc` 资源来自生成的 loader+driver wasm、compiler bundle 和原有独立 guest wasm。
- 生成资源脚本扩展为同时输出 C 数组与长度。
- `QZ_QZC_TS=OFF` 仍生成零长度 stub，不要求 Node/wasm 工具链。
- CTest 与 CI 继续测试最终 `qz_qzc`，不测试 qzc-bootstrap 代替最终产物。

## 错误与失败模式

- driver wasm 缺失或损坏：qzc-only loader 发送 `qzc-error`，C 显式失败。
- guest FS 读取失败：`__qzcReadFileSync` 抛异常，driver 发送 `qzc-error`。
- compiler bundle eval 失败：driver 发送 `qzc-error`，不静默继续。
- wasm trap 或 guest abort：loader 的 qzc-only `catch` 发送 `qzc-error`；实现必须验证该 catch 覆盖嵌套 guest 的 trap 路径。
- 子进程死亡：依赖 qzjs 现有 error message 通道上报；若验证发现未覆盖，则在该通道补齐 crash 通知后才允许合并本设计。
- mailbox 通道死亡：C 接收返回错误并清理临时文件。
- 编译中断/超时：不使用任意固定编译上限；用户中断或上述显式错误通道终止等待。
- 临时文件清理：所有 `goto cleanup` 路径统一删除 driver wasm 和 compiler bundle 临时文件。

## 验收标准

1. qzc-bootstrap 能把 `qzc_bootstrap.ts` 编译成恰好两个文件。
2. 最终 qzc 的驱动资源来自 Stage 1 生成 artifact，而非直接执行 JS bundle。
3. 最终 qzc 编译并运行现有普通 TS fixture，输出正确。
4. 多文件 import、async/generator、17 MiB 大模块和 tamper-hash e2e 全部通过。
5. guest contract 证明只有 `qz_host.*`，并包含 `fs_read_sync/post_message`。
6. 普通用户 loader fixture 证明新增 qzc-only 行为未改变 sibling wasm 加载和入口调用。
7. nested-guest smoke 证明 compiler bundle eval 所需 globals 齐备，并能完成 17 MiB 大模块 fixture；内存/table 不足时有已验证的回退路径。
8. `qz_recv_message(-1)` 行为测试通过。
9. trap/crash 路径证明 qzc-error 或现有 error message 能终止 C 等待。
10. `QZ_QZC_TS=OFF` bytecode-only 构建不依赖 Node/TS/wasm 资源。
11. 完整 CTest 通过；无新增 runtime sidecar，qzc 公共输出仍为 JS+wasm 两文件。

## 待builder决定

- 临时文件的命名与清理辅助函数复用方式。
- UTF-8 encoder/decoder 放在薄 TS driver 还是独立 guest helper。
- Stage 1 custom command 的依赖粒度和并行构建策略。
