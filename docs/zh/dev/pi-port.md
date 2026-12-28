---
title: 把 pi 移植到 qzjs
description: 通过 Node 兼容层在 qzjs 上运行 pi coding agent（badlogic/pi-mono，@mariozechner/pi 0.73.1），以及 AOT 线对它能做到什么。
---

# 把 pi 移植到 qzjs

pi = `badlogic/pi-mono`，即 `@mariozechner/pi-*` 这套 TypeScript agent。本文记录依赖评估、最小移植、AOT 尝试与 qzjs 还缺的能力。可运行的移植在 `examples/pi-port/`（驱动脚本、入口与 Intl 垫片）。

测试版本：pi **0.73.1**（安装在 `/home/gem/.omp/plugins/node_modules/@mariozechner`）。这些包是 ESM，因此移植用 esbuild 把它们打进兼容层的 IIFE 入口。

## 依赖矩阵

pi 自身 import 的 Node 内建模块：

| 内建 | 使用方 | qzjs 兼容层 |
|---|---|---|
| `fs`、`fs/promises`、`path`、`os`、`url`、`module`、`crypto`、`events`、`stream`、`stream/promises`、`perf_hooks`、`string_decoder` | 所有包 | 已有 |
| `child_process` | pi-coding-agent（bash 工具、包管理） | 形状存在，调用即抛 |
| `readline` | pi-coding-agent、pi-tui（终端输入） | **原缺，已补** |
| `http`、`https`、`net`、`tls` | provider SDK / undici | 已有（基于 `serve`/fetch 的形状） |

传递的 npm 依赖（打包进 bundle）：provider SDK `openai`、`@anthropic-ai/sdk`、`@google/genai`、`@mistralai/mistralai`、`@aws-sdk/client-bedrock-runtime`、`proxy-agent`、`undici` 7；格式化/UI `chalk`、`marked`、`cli-highlight`、`get-east-asian-width`、`mime-types`；工具库 `typebox`、`diff`、`glob`、`minimatch`、`ignore`、`yaml`、`uuid`、`strip-ansi`、`proper-lockfile`、`hosted-git-info`、`jiti`、`file-type`、`extract-zip`、`partial-json`。

原生/平台模块（移植时标为 external）：

| 模块 | 作用 | 状态 |
|---|---|---|
| `@mariozechner/clipboard`（+ `-linux-x64-gnu`） | 剪贴板，可选 | external，用到才加载 |
| `@silvia-odwyer/photon-node` | 图像处理（wasm/原生） | external |
| `koffi` | FFI，pi-tui 可选 | external |

## 能跑什么

`examples/pi-port/run.mjs` 把入口与兼容层一起打包后在 qzjs 上运行：

| 命令 | 结果 |
|---|---|
| `run.mjs cli --version` | `0.73.1` |
| `run.mjs cli --help` | 完整帮助文本（命令、选项、工具） |
| `run.mjs cli list` | `No packages installed.` |
| `run.mjs cli -p ... "say hi"` | **卡在 provider**：TypeScript 扩展现在能经 jiti 加载（缺口 4–5 已修），但 CLI 停在 `No API key found for the selected model` |
| `run.mjs agent` | 用 pi 的 **faux provider** 跑一个真实 agent turn：`EVENTS agent_start,turn_start,message_start,message_end,message_start,message_update,message_update,message_update,message_end,turn_end,agent_end`，`MESSAGES 2`，`LAST [{"type":"text","text":"hello from pi"}]` |

agent 用例跑的是 pi-agent-core 的真实循环 + pi-ai 注册的 faux provider：无网络、无 TUI，但 turn/message 机制与 coding agent 相同。

## 发现的缺口

已在兼容层修复（`examples/node-compat/index.ts`）：

1. **缺 `readline` / `readline/promises`**：补了按行切分与终端辅助函数（非 TTY 时为空操作）。
2. **缺 `diagnostics_channel.tracingChannel`**：lru-cache 在加载期调用；补了 channel 组与空操作 `trace*`。
3. **缺 `process.stdin`**：pi 读 `process.stdin.isTTY`，非交互路径还等待 stdin 的 `end`；层里现在是 `isTTY=false` 的 EventEmitter，`resume()` 时发出一次 `end`（selftest 覆盖）。
4. **`module.Module` 实例形状**：jiti 用 `new Module(id)` 构造，并把 `module.exports` 当作 CommonJS 的 `exports` 来求值扩展。层里的 `Module` 只是空函数，`exports` 为 undefined，转译后的扩展第一条 `Object.defineProperty(exports, ...)` 就抛 `not an object`。构造器现在初始化 Node 24 的字段（`id`、`path`、`exports`、`filename`、`loaded`、`children`），对拍覆盖。
5. **package.json `exports`**：require 解析器原先只读 `main`，只有 `exports` 的包（`typebox`，pi 的依赖）解析失败，jiti 把裸名当成 `/typebox` 路径。解析器现在先按 `"."` 子路径与 `require` / `node` / `default` 条件解析 `exports`，再回落 `main` / `index`（selftest 覆盖条件选择）。

由移植垫片解决：

6. **qzjs 没有 `Intl`**：pi 只用 `Intl.Segmenter`（pi-tui 宽度），`intl-shim.js` 近似字素切分并提供格式化器形状。

仍然存在的缺口：

7. **`process.exit()` 无法真正退出**：兼容层实现是抛错；pi 在打印 `--version` 后调用它。输出仍会出现，但运行时不会按需终止。
8. **`child_process` 与 `worker_threads.Worker` 在兼容层直接抛**：pi 的 bash 工具与 worker 用法都跑不了。
9. **没有 TTY**：pi-tui 能输出文本，但交互输入需要真实终端与 `readline` raw mode。
10. **原生 addon**（`clipboard`、`photon-node`、`koffi`）无法加载；移植把它们 external，pi 的可选路径降级。

## AOT 结果

`qzc` 接受移植 bundle（`--wasm`），pi 的 agent 入口在 AOT 编译器产出的 wasm guest 里已经能端到端跑通：

- 输入：打包后的 agent 入口 6.4 MB。
- 输出：`agent.js`（loader）+ `agent.wasm`（**约 60 MB**），编译约 1.5–2.5 分钟。
- `QZJS=build_rt/qzjs QZC=build/qzc node examples/pi-port/run.mjs aot` 退出码 0，输出与宿主路径一致：
  `EVENTS agent_start,turn_start,message_start,message_end,message_start,message_update,...,message_end,turn_end,agent_end`，
  `MESSAGES 2`，`LAST [{"type":"text","text":"hello from pi"}]`（`message_update` 的条数随 faux provider 的随机分块变化）。

此前卡住并已修掉的三处问题：

- **wasm guest 栈**：wasm-ld 默认只给 64 KiB C 栈，远小于 QuickJS 假设的 1 MiB；且 `stack_top < stack_size` 让 JS 栈上限失效，深层 interp 初始化（约 96 KiB）冲穿阴影栈写坏 `.bss` 与 `JSRuntime`，表现为 `JS_CreateProperty` 的越界读。guest 目标现链接 2 MiB 栈，`qz_guest_create` 把 QuickJS 上限定为 512 KiB，深递归会抛可捕获的 `RangeError`。
- **guest 没有 `globalThis.qzjs`**：按分层规则 guest 不跑 qzjs polyfill。`examples/node-compat` 在 `globalThis.qzjs` 缺失时用 guest 的同步读原语（`__qzcReadFileSync`）兜底 `readFileSync`/`existsSync`；pi agent 路径本身不做 fs 调用（已通过宿主路径打点验证）。
- **AOT guest 缺 web 全局**：`examples/pi-port/web-shim.js` 在 qzjs polyfill 缺失时补齐 `AbortController`/`AbortSignal`（pi-agent-core 生命周期）与 `structuredClone`（pi-ai 消息拷贝/校验）；在 qzjs 宿主上自动 no-op。

## qzjs 需要补的能力

按对 pi 的阻塞程度排序：

1. **`Intl`**，至少 `Segmenter`（TUI 宽度）；更完整的 Intl 对 provider SDK 有帮助。
2. **`process.exit()`** 的真实进程语义。
3. **`child_process`**（或宿主提供的工具桥）供 bash 工具使用。
4. **`worker_threads`** 供需要并行的扩展。
5. **TTY / raw-mode readline** 供交互式 TUI。
6. **原生 addon 的替代**：剪贴板（可选）、图像处理、FFI。
7. **HTTP 客户端的地址族回退**（双栈 `localhost`）。
8. **guest 内仅宿主 `qzjs` 才有的 API**：pi 路径只用到同步文件读（加上纯 JS 的 `AbortController`/`structuredClone` 垫片），已由 node-compat 兜底。依赖其余 `qzjs` 面的模块在 AOT guest 内仍需经由 `qz_host.*` 桥接，或留在宿主引擎上运行。

## 复现

```sh
make build                       # 或使用真实 I/O 构建：QZJS=build-modes/qzjs
node examples/pi-port/run.mjs cli --version
node examples/pi-port/run.mjs cli --help
node examples/pi-port/run.mjs agent
node examples/pi-port/run.mjs aot  # 约 2.5 分钟：qzc --wasm 后运行 loader
```

`PI_ROOT` 默认 `/home/gem/.omp/plugins/node_modules`，需要时指向别的安装。
