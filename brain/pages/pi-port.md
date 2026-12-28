---
id: pi-port
title: "pi 移植与 AOT 实测（@mariozechner/pi 0.73.1）"
category: project
status: active
created: "2026-12-19T14:07:04"
updated: "2026-12-28T09:34:06"
---

<!-- compiled_truth -->
pi（badlogic/pi-mono，@mariozechner/pi 0.73.1）经 Node 兼容层在 qzjs 上可运行：pi --version / --help / list，以及用 faux provider 跑完整 agent turn（agent_start…agent_end，2 条消息）。可运行产物在 examples/pi-port/，完整报告见 docs/dev/pi-port.md。

移植改动：兼容层补 readline/readline-promises、diagnostics_channel.tracingChannel、process.stdin；Intl（pi 只用 Segmenter）与 AOT 所需 AbortController/AbortSignal/structuredClone 由 examples/pi-port 的垫片近似/补齐，宿主已有时 no-op。未解决：process.exit 不能真退出、proper-lockfile 打印栈、child_process/worker_threads 直接抛、无 TTY、原生 addon（clipboard/photon-node/koffi）不可加载。

AOT 结论：qzc --wasm 编译 6.4MB agent 入口（约 2 分钟，约 60MB wasm），QZJS=build_rt/qzjs QZC=build/qzc node examples/pi-port/run.mjs aot 已端到端跑通 faux agent turn（EVENTS agent_start…agent_end、MESSAGES 2、LAST [{"type":"text","text":"hello from pi"}]），输出与宿主路径一致（message_update 条数随随机分块变化）。此前阻塞是三处叠加：wasm guest 默认 64KiB 栈小于 QuickJS 1MiB 栈假设且栈上限失效，模块初始化写坏 .bss/全局状态（已链接 2MiB 栈 + JS 上限 512KiB）；guest 无 qzjs polyfill 导致 node-compat 顶层读 globalThis.qzjs.fs 失败（node-compat 缺 qzjs 时改用 __qzcReadFileSync 同步读兜底）；AOT guest 缺 AbortController/AbortSignal/structuredClone（pi-port web-shim 补齐）。guest 仍不运行 qzjs polyfill。


## Timeline

- time: 2026-12-19T14:07:04
  kind: decision
  summary: "Created this page: pi 移植与 AOT 实测（@mariozechner/pi 0.73.1）"
  source: pi port 2026-12-19
  affects: [pi-port]

- time: 2026-12-19T14:07:04
  kind: decision
  summary: "pi CLI 与 agent loop 在 qzjs 上可运行；AOT 能编译但跑不了异步入口"
  source: pi port 2026-12-19
  affects: [pi-port]

- time: 2026-12-20T00:21:23
  kind: decision
  summary: "AOT new Promise 已支持：wasm 闭包实参物化为 JS 函数（同一蹦床），executor 同步执行、then 走微任务。pi 异步入口仍无输出，下一缺口是 timer/事件循环宿主面。"
  source: commit f4ea675a
  affects: [pi-port]

- time: 2026-12-20T01:06:05
  kind: decision
  summary: "AOT 定时器宿主面已落地：setTimeout/setInterval/clear* 经 qz.timer_set/timer_clear，in-module 由 qz_tick 驱动、JS 宿主用原生事件循环。最小探针 await Promise.resolve() 仍不恢复，下一阻塞是 async/await 续体。"
  source: commit 0cdc3dbe
  affects: [pi-port]

- time: 2026-12-20T01:31:48
  kind: decision
  summary: "AOT async 续体仍不自动恢复：await Promise.resolve() 后不继续，除非返回的 promise 挂上真实 then 回调（空箭头 then 仍不恢复）；Promise 构造与定时器已通。下一步查 QuickJS async function 与句柄生命周期的交互。另 queueMicrotask/setImmediate 已接入 AOT。"
  source: "commit 1b9ada39; probes /tmp/opencode/aotprobe p10/pa/pb/pn"
  affects: [pi-port]

- time: 2026-12-20T06:34:20
  kind: evidence
  summary: "AOT async 续体实测新证据（2026-12-20）：await 之后的续体确实执行（继续体里 throw 的 Error 被 rejection tracker 观察到），外层 promise 也会 resolve；但续体里的 console.log 不产生输出、也不到达 qz.log，而同位置的 String(1) 正常。先前探针里挂带副作用的 then 回调才让 resumed 出现。下一步：查 await 后 console 绑定与 g_current_rt/句柄表的关系。探针在 /tmp/opencode/aotprobe（plogthrow/pcon/pe）。"
  source: "probes /tmp/opencode/aotprobe; build 2026-12-20"
  affects: [pi-port]

- time: 2026-12-20T07:31:11
  kind: evidence
  summary: "AOT 定时器嵌套闭包缺陷（2026-12-20）：在函数内 arm 的 setTimeout，回调为 wasm 闭包时不会触发（模块级闭包会触发；函数内传 console.log 这类宿主函数回调也会触发）。探针 p9d/p9e：arm(){ setTimeout(()=>{globalThis.__t=2},0) } 后 __t 仍 undefined；arm(){ setTimeout(console.log,0) } 能输出。stdout 丢失问题已由 81f1f257 修复（qz_destroy flush）。"
  source: probes /tmp/opencode/aotprobe p9c/p9d/p9e
  affects: [pi-port]

- time: 2026-12-20T07:49:22
  kind: evidence
  summary: "AOT 回调内宿主对象属性写失败（2026-12-20）：在 setTimeout 回调里 (Math as any).__x=1 后读回 undefined，(globalThis as any).__t=2 同样丢失；同一回调里 Math.floor 读正常、POJO o.b=2 写入正常，模块顶层对 globalThis 的写入也正常。探针 p9g/p9h。说明写路径在 job 回调内静默失效，不是定时器未触发（回调确实执行）。"
  source: probes /tmp/opencode/aotprobe p9g/p9h
  affects: [pi-port]

- time: 2026-12-20T08:18:22
  kind: evidence
  summary: "AOT 回调内宿主写更新（2026-12-20）：给 qz.prop_set / qz.object_set 加打印后，setTimeout 回调里的 (Math as any).__x=1 与 (globalThis as any).__t=2 都没有走到这两个原语，而读 Math.floor 与 POJO 字段写正常。说明赋值在发射层被路由到别的路径（疑似按 0x7FF9 内存基址快路径）。下一步：对 p9h 产物 wasm2wat，定位该赋值附近的 call 目标。g_current_rt pin 的试改已回退（未能解释现象）。"
  source: "probes /tmp/opencode/aotprobe p9g/p9h; build 2026-12-20"
  affects: [pi-port]

- time: 2026-12-21T08:12:09
  kind: evidence
  summary: "pi AOT 停滞根因已定位（2026-12-20）：interp 字节码求值失败，错误为 TypeError: cannot read property 'fs' of undefined —— 打包代码读 globalThis.qzjs.fs，而 AOT guest 没有 qzjs polyfill 全局（只有 __native__/__qzcReadFileSync）。不是 wasm 栈问题（加大栈只改变错误形态）；下一步在 guest 内提供/运行 polyfill。"
  source: "probes examples/pi-port/.build/aot; commit pending"
  affects: [pi-port]

- time: 2026-12-21T09:07:12
  kind: reversal
  summary: "方向更正（quadra）：AOT guest 缺 globalThis.qzjs 不是缺口、不能在 guest 内跑 polyfill。边界规则是 wasm 内引擎只给 qzvm，qzjs polyfill 只在 wasm 外的宿主 JS 引擎；因此 pi 入口依赖 polyfill 是边界问题，需设计裁决（把 interp 交给宿主引擎或拒绝此类模块）。此前「下一步在 guest 内运行 polyfill」的结论作废。"
  source: quadra boundary directive 2026-12-20
  affects: [pi-port]

- time: 2026-12-21T13:03:40
  kind: decision
  summary: "方向裁定（quadra）：wasm 引擎本身即沙箱，不需要额外隔离；wasm 内的内存信息一律经 qz_host 导入的 qzjs API 获取，不在 wasm 外部探测。现状核查：process.memoryUsage/resourceUsage/cpuUsage 实现在宿主引擎侧的 pal（给 wasm 外的 polyfill 用），没有在 wasm 内探测宿主内存或 wasm 线性内存；AOT interp 若需要内存信息，应新增 qz_host.memory_usage 由 qzjs 实现，而不是外部读取。"
  source: quadra ruling 2026-12-21
  affects: [pi-ports]

- time: 2026-12-28T09:34:06
  kind: decision
  summary: "pi AOT 端到端跑通：guest 栈/缺失全局三处修复"
  source: "commit pending; pi AOT run 2026-12-28"
  affects: [pi-port]

- time: 2026-12-28T09:34:06
  kind: reversal
  summary: "推翻 2026-12-21「不是 wasm 栈问题」的结论：stack=64KiB 冲穿 .bss 导致 JSRuntime.class_array 变 0x40016，JS_CreateProperty 越界读（agent.wasm func[498] offset 0x5b682）是 OOB 真根因；修 fs TypeError 后暴露。修复：guest 链接 2MiB 栈 + QuickJS 上限 512KiB（2MiB 时 1MiB 上限在 Node 宿主 wasm 栈先溢出，512KiB 可抛可捕获 RangeError）。验证：pi AOT 真实运行输出 EVENTS/MESSAGES 2/LAST hello from pi。"
  source: "pi AOT 2026-12-28; test_qzc_guest_contract"
  affects: [pi-port]

- time: 2026-12-28T09:34:06
  kind: decision
  summary: "边界裁决落地：guest 不运行 qzjs polyfill。examples/node-compat 在缺 globalThis.qzjs 时用 __qzcReadFileSync/存在检查兜底 fs 模块初始化（pi agent 路径无 fs 调用）；pi 额外需要的纯 JS web 全局用 examples/pi-port/web-shim.js（AbortController/AbortSignal/structuredClone，宿主已定义时 no-op）。验证：QZJS=build_rt/qzjs QZC=build/qzc node examples/pi-port/run.mjs aot rc=0，输出与 run.mjs agent 一致。"
  source: pi AOT 2026-12-28
  affects: [pi-port]
