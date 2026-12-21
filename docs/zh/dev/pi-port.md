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

`qzc` 接受移植 bundle（`--wasm`），所以 pi 的 agent 入口确实走了一遍 AOT 编译器：

- 输入：打包后的 agent 入口 6.3 MB。
- 输出：`agent.js`（24 KB loader）+ `agent.wasm`（**60.3 MB**），编译约 1.5–2.5 分钟。
- 在 qzjs 上运行 loader：退出码 0，**没有任何输出**。

最小探针把原因钉在 AOT 运行时而不是 pi：

| 探针 | 结果 |
|---|---|
| `console.log("AOT hello", 1 + 2)` | 正常输出 |
| `var x = Promise.resolve(1)` | 正常解析（`[object Promise]`） |
| `new Promise(res => res(1)).then(v => console.log(v))` | executor 同步执行，`then` 回调在微任务队列运行 |
| `setTimeout(fn, 0)` | 正常 arm 宿主定时器；回调由 tick 循环（in-module）或 JS 事件循环触发 |
| `async function f(){ await Promise.resolve(); console.log("done") }` | 打印 `done` |
| `async function f(){ await new Promise(r => setTimeout(r, 0)); console.log("done") }` | 打印 `done`（interp 代码也能看到定时器全局） |

Promise 构造、定时器与 await 续体现在在最小程序里都能工作：闭包实参物化为 JS 函数，宿主持有由 `qz_tick`（in-module）或原生事件循环（JS 宿主）驱动的定时器表，interp 代码也能看到定时器全局。pi 入口的 AOT 运行仍然没有输出，但失败已定位：求值 interp 副本时抛 `TypeError: cannot read property 'fs' of undefined`，因为打包代码读取 `globalThis.qzjs.fs`。该全局属于 qzjs 的 polyfill，按分层规则只由 wasm 之外的宿主 JS 引擎提供；wasm 内的引擎（qzvm）不提供它。因此这是边界问题，不能靠在 guest 内运行 polyfill 来「修」。AOT 是把 interp 代码交给宿主引擎，还是拒绝依赖 polyfill 的模块，需要设计裁决。

## qzjs 需要补的能力

按对 pi 的阻塞程度排序：

1. **`Intl`**，至少 `Segmenter`（TUI 宽度）；更完整的 Intl 对 provider SDK 有帮助。
2. **`process.exit()`** 的真实进程语义。
3. **`child_process`**（或宿主提供的工具桥）供 bash 工具使用。
4. **`worker_threads`** 供需要并行的扩展。
5. **TTY / raw-mode readline** 供交互式 TUI。
6. **原生 addon 的替代**：剪贴板（可选）、图像处理、FFI。
7. **HTTP 客户端的地址族回退**（双栈 `localhost`）。
8. **依赖 qzjs polyfill 的 interp 代码如何处置的设计裁决**（如 `globalThis.qzjs.fs`）：polyfill 只在 wasm 外的宿主引擎，guest 不能运行它。可把 interp 交给宿主引擎，或拒绝此类模块。

## 复现

```sh
make build                       # 或使用真实 I/O 构建：QZJS=build-modes/qzjs
node examples/pi-port/run.mjs cli --version
node examples/pi-port/run.mjs cli --help
node examples/pi-port/run.mjs agent
node examples/pi-port/run.mjs aot  # 约 2.5 分钟：qzc --wasm 后运行 loader
```

`PI_ROOT` 默认 `/home/gem/.omp/plugins/node_modules`，需要时指向别的安装。
