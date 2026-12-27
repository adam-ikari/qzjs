---
id: node-compat-layer
title: "Node 兼容层：只用 qzjs JS API，不加载原生 addon"
category: decision
status: active
tags: [node, compat, next, abi]
created: "2026-12-14T14:28:50"
updated: "2026-12-28T07:54:15"
---

<!-- compiled_truth -->
兼容层是 qzjs 之上的可替换消费者，只用 qzjs 的 JS API（qzjs.*、navigator、fetch/serve、sqlite、Worker、W3C fs），不用内部头文件，不进入内核。

不提供加载 .so/.node 的 API：原生 addon 依赖平台与架构，违反跨平台定位。N-API 是 C ABI，在只有 JS API 的公开面上无法实现，不在兼容层范围。require(".node") 必须响亮失败（ERR_DLOPEN_FAILED）。V8/NAN addon、inspector、vm 的 V8 专属行为、v8 堆统计同样不支持。

兼容范围（用户裁决 2026-12-14）：只兼容 Node 的 JS API 面，不承诺完全兼容 Node。判据是 Node 文档里 JS 可见的内建模块与行为；不追求 V8 内部、C++ 绑定、进程/线程模型、性能特征与未文档化细节的等价。兼容度按模块计分，结论必须由同一产物在 qzjs 上回归得出。

验收目标是 examples/next-app（真实 Next 工程）。对 Next 工程的最小修改：next.config.mjs 设 output:"standalone" 与 images:{unoptimized:true}，消除运行期 sharp。next build 仍在 Node 执行；运行期由 qzjs 承担，.next/standalone/server.js 是纯 JS，产物无 .node 文件。

方法：esbuild 预打包 server.js（--external:node:*）得到静态依赖清单，在 qzjs 上跑同一产物，第一处失败即下一个实现项，逐项补齐并用同一产物回归。文档见 docs/dev/node-compat.md。

同步 fs（用户裁决 2026-12-14）：qzjs 公开同步能力。PAL 提供路径级同步操作（stat/lstat/mkdir/readdir/unlink/rmdir/rename/realpath/chmod/access）与 fd 操作（open 带 flags/mode、read/write、pread/pwrite、ftruncate/fsync/close/fstat），qzjs.fs 的同步面直接映射；Node 的参数与错误语义由兼容层实现。理由：Next standalone 在 require 阶段就调用 readFileSync，而 W3C 面只有 async（sync access handle 的打开本身是 async），兼容层无法从 async 造出同步，也不允许依赖内部 __native__。qzjs 同时公开 qzjs.evalScript(code, filename)，字符串来源的模块代码在栈帧与断点里保留真实文件名。

实测（2026-12-14 更新）：examples/next-app 用 Next 16.5.1 构建出 .next/standalone，esbuild 预打包 server.js 后静态依赖 38 个 Node 内建模块。standalone server 已在 qzjs 上启动：/、/about（预渲染页面）与 /api/hello（动态 route handler）都返回 200。兼容层当前覆盖：Buffer、url、util、assert、string_decoder、os、crypto（含同步 sha1/sha256）、process、fs、stream、http/https、net/tls/vm/v8/inspector/tty/zlib/dns/querystring/async_hooks 形状、OpenTelemetry no-op，以及最小 require。文件/包加载器（node_modules + exports 解析）目前在实验脚手架里，尚未移入兼容层。

## 边界（2026-12-24 明确）

- 不进入 qzjs 内核、`src/polyfill` WinterTC bundle、`src/qzvm` 或 `libqzvm*.wasm` guest，也不是 AOT 目标（详见 [[qzjs-qzvm-wasm-node-boundary]] 与 `docs/dev/node-compat.md`「边界」章节）。
- 只使用 qzjs 公开 JS API（`globalThis.qzjs`、WinterTC 全局、`Worker`、timer、W3C fs）；不得依赖内部 `__native__`/PAL 或内部头文件；不新增 C 代码。
- **已知偏差（审计 2026-12-24）**：`examples/node-compat/index.ts` 仍直接读取 `g.__native__`（`pid`/`ppid`/`execPath`/`kill`/`getuid`/`getgid`/`cwd`、`os.*` 宿主事实、`memoryUsage`/`cpuUsage`/`resourceUsage`、`writeStdout`/`writeStderr`、`execSync`）。待相关能力公开到 `qzjs` JS API 后移除；不得把 `__native__` 升格为公开契约。


## Timeline

- time: 2026-12-14T14:28:50
  kind: decision
  summary: "Created this page: Node 兼容层：只用 qzjs JS API，不加载原生 addon"
  source: created via brain create-page
  affects: [node-compat-layer]

- time: 2026-12-14T14:28:50
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [node-compat-layer]

- time: 2026-12-14T15:41:35
  kind: decision
  summary: Recorded the public sync fs decision and the Next standalone findings
  source: "user decision 2026-12-14 + next-app experiment"
  affects: [node-compat-layer]

- time: 2026-12-14T15:41:35
  kind: decision
  summary: "Public sync fs primitives decided and implemented; Next standalone now blocks on Node http/stream"
  source: "user decision 2026-12-14 + next-app experiment"
  affects: [node-compat-layer]

- time: 2026-12-14T17:01:17
  kind: decision
  summary: "Next standalone server boots on qzjs; record the compat surface added"
  source: next-app experiment 2026-12-14
  affects: [node-compat-layer]

- time: 2026-12-14T17:01:17
  kind: decision
  summary: "Next standalone server boots on qzjs; compat surface expanded (stream/http/module shims)"
  source: next-app experiment 2026-12-14
  affects: [node-compat-layer]

- time: 2026-12-14T17:13:51
  kind: decision
  summary: "Scope: Node JS API only, no promise of full Node compatibility"
  source: user decision 2026-12-14
  affects: [node-compat-layer]

- time: 2026-12-14T17:13:51
  kind: decision
  summary: "Scope fixed: Node JS API surface only, no promise of full Node compatibility"
  source: user decision 2026-12-14
  affects: [node-compat-layer]

- time: 2026-12-14T18:37:04
  kind: decision
  summary: "Next standalone: render server initialize succeeds; failure is an anonymous Turbopack frame inside the render request, not attributable with the current stack"
  source: next-app experiment 2026-12-14
  affects: [node-compat-layer]

- time: 2026-12-14T21:47:53
  kind: decision
  summary: Next standalone now serves pages and route handlers on qzjs
  source: next-app experiment 2026-12-14
  affects: [node-compat-layer]

- time: 2026-12-14T21:47:53
  kind: decision
  summary: "Next standalone serves /, /about and /api/hello with 200 on qzjs; qzjs.evalScript gives string evals real filenames"
  source: next-app experiment 2026-12-14
  affects: [node-compat-layer]

- time: 2026-12-15T03:13:07
  kind: decision
  summary: "App-page dynamic SSR blocked on async context propagation: qzjs has no engine-level AsyncLocalStorage, and a JS approximation cannot satisfy Next's workStore/workUnit invariants"
  source: next-app experiment 2026-12-15
  affects: [node-compat-layer]

- time: 2026-12-15T08:32:35
  kind: decision
  summary: "Engine-level async context landed (see async-context-propagation); the remaining Next failure is a render-pipeline hang, no longer an AsyncLocalStorage invariant"
  source: next-app experiment 2026-12-15
  affects: [node-compat-layer]

- time: 2026-12-15T10:22:08
  kind: decision
  summary: "Stream layer switched to readable-stream (OSS) instead of the hand-written shim; buffer module gains isUtf8/isAscii"
  source: user decision 2026-12-15
  affects: [node-compat-layer]

- time: 2026-12-15T11:13:08
  kind: decision
  summary: "Stream lifecycle invariants hold in isolation (PassThrough->pipe->Writable->async iterator, and late iterator after end both complete); readable-stream is not the defect. Remaining Next SSR hang is suspected event-loop ordering/context restoration or web<->node stream composition; next step is a minimal tee/pipe repro extracted from Next's render pipeline."
  source: minimal repro 2026-12-15
  affects: [node-compat-layer]

- time: 2026-12-15T13:59:50
  kind: decision
  summary: "readable-stream fromWeb/toWeb need optional web-streams-adapter; compat layer now adapts with qzjs WHATWG streams (fromWeb: async iterator pump into Readable; toWeb: drain from ReadableStream pull). Root / now reaches the render pipeline and answers 500 from a later _transform() is not implemented inside Next's turbo runtime, not from a stream conversion TypeError."
  source: next-app experiment 2026-12-15
  affects: [node-compat-layer]

- time: 2026-12-15T22:44:53
  kind: evidence
  summary: "app-page / 请求现状：路径解析拿到 appFile 后进入 render（IR init done），响应由 sendRenderResult 以 500 结束。500 的来源是 Next 错误页写 response 时命中 Writable 基类 _write（Node 对缺 write 选项的 Writable 的标准 ERR_METHOD_NOT_IMPLEMENTED），兼容层的 ServerResponse 自带 _write，不是兼容层缺陷。早前 _transform() not implemented 的实例在 harness 里 own _transform 消失，疑为 harness 的 Proxy 成员审计包装干扰（own 数据属性遮蔽原型，proxy get 直接返回，hasOwnProperty 走 trap 报 false），非 qzjs 行为。结论：剩余阻塞点是 Next render 管线本身的行为差异，不是 stream 转换或适配缺失。"
  source: next-app experiment 2026-12-15
  affects: [node-compat-layer]

- time: 2026-12-18T12:52:49
  kind: evidence
  summary: "Next app pages serve on qzjs (2026-12-18). Root causes were in the compat layer, not Next: (1) process.nextTick dropped arguments after the callback, but readable-stream's Writable finish path calls nextTick(fn, stream, state) -> needFinish(undefined) threw inside the microtask, finish was never emitted, and the serve callback (resolves only when res.end() completes) stayed pending: every response hung; (2) EventEmitter.emit called listeners as plain functions; Transform's prefinish listener reads this._final -> PassThrough errored instead of end/finish; (3) require treated an existing directory ('../router/utils') as a file (EISDIR) instead of package main/index; (4) sendResponse appended a second Content-Length when the handler set one in another casing, which undici rejects. Acceptance is now route-based: next-standalone-smoke fetches /, /about and /api/hello and requires 200 from each; a layer-only selftest (examples/node-compat/selftest.mjs) runs without Next. Verified: smoke all 200, httpserver e2e 40/40, ctest -L offline 42/42."
  source: "commits 0cec32b9, e75cd85a; examples/node-compat"
  affects: [node-compat-layer]

- time: 2026-12-18T13:55:09
  kind: evidence
  summary: "Compression path closed (2026-12-18): streaming zlib is now real (Transform over CompressionStream/DecompressionStream; sync entries throw instead of returning input unchanged), and flushHeaders goes through writeHead. The latter is the subtle one: Node's flushHeaders emits the header block, so on-headers hooks (Next's compression) decide while headersSent is still false. Setting headersSent directly made the hook drop Content-Encoding, and the client received gzip bytes labeled as plain text. Acceptance: the smoke negotiates compression and every route still returns the expected status/body; five concurrent dynamic renders agree in size."
  source: "commit 3ceb60d1, 7ea23653"
  affects: [node-compat-layer]

- time: 2026-12-18T14:14:49
  kind: evidence
  summary: "Node-vs-qzjs byte parity of the standalone responses (2026-12-18): /, /about and /api/hello are byte-identical; dynamic streamed pages differ by 14 bytes -- the head's noModule script is emitted before <!DOCTYPE html> on qzjs while Node keeps it at the end of <head> (/greet/qz 5487 vs 5473 B, /stream 6108 vs 6094 B). Tried setImmediate as a microtask (much worse: 6615 B) and a priority nextTick queue (no change), both reverted. Suspected cause is scheduling order: the layer's setImmediate is setTimeout(0) and the host exposes no check-phase callback."
  source: "manual byte comparison, ports 3230 vs 3232"
  affects: [node-compat-layer]

- time: 2026-12-18T18:05:20
  kind: reversal
  summary: "Next 流式页面 noModule script 前置的根因不是 setImmediate 调度（在 Node 上把 setImmediate 换成 setTimeout(0) 输出不变），而是兼容层 Buffer 缺少 indexOf：TypedArray.indexOf 按单元素比较，indexOfUint8Array 找不到 </head>。补齐 Buffer#indexOf/#lastIndexOf/#includes 后所有 smoke 页面与 Node 逐字节一致（5c564813）。"
  source: "node-compat 差分实测 2026-12-18"
  affects: [node-compat-layer]

- time: 2026-12-18T18:14:02
  kind: note
  summary: "更正上一条：八个 smoke 路由里七个与 Node 逐字节一致；/boom 错误页仍少一个 70 字节 async script chunk（Node 4812B vs qzjs 4742B），文档已按此修正（5f5ed54e）。"
  source: "Node oracle 对比 2026-12-18"
  affects: [node-compat-layer]

- time: 2026-12-18T21:19:20
  kind: decision
  summary: "跨引擎不可逐字节比较的字段只归一化该字段：Next 错误页的 digest 是 stringHash(message + stack)，stack 是引擎输出（QuickJS vs V8），/boom 整页不再跳过，14 条路由与 Node 一致。setImmediate 仍是 timer 轮次（宿主无 check 阶段），已作为已知语义差异写在 polyfill 注释。"
  source: "next-standalone smoke 2026-12-18 (c345fd73, 9478c8c4)"
  affects: [node-compat-layer]

- time: 2026-12-18T22:10:47
  kind: evidence
  summary: "uv_check 不能实现 setImmediate 的 check 阶段：JS 回调在 qz_tick（uv_run 之后）执行，check 的注册晚于本轮 check 阶段；且只有 check handle 时 libuv 的 poll timeout 是 -1，会在 epoll 上无限阻塞（实测 Next /greet/qz 挂起，0% CPU）。setImmediate 保持零延迟 timeout，顺序差异登记为 parity 的 KNOWN。"
  source: "uv_check 实验 2026-12-18（已回滚，未提交宿主改动）"
  affects: [node-compat-layer]

- time: 2026-12-19T00:42:03
  kind: evidence
  summary: "Next middleware 在 qzjs 上跑通：vm context 用 with(sandbox) 求值并把顶层声明拷回（sandbox 即 global，非 realm 隔离）；补齐 module.createRequire、diagnostics_channel、perf_hooks、util/types、util.debuglog、buffer.File、stream/web 全套、Timeout 对象。SMOKE_ORACLE=1 15 条路由与 Node 一致（84e44c59）。console 按 WHATWG Console Standard 重写，Error.stack 补消息头（6596e112）。"
  source: next-standalone smoke 2026-12-19
  affects: [node-compat-layer]

- time: 2026-12-19T01:41:19
  kind: evidence
  summary: "Server Actions 在 qzjs 上跑通：/action 的 form post 最终 redirect 到 /about?n=42。缺口：fetch polyfill 缺 Body.formData（补 multipart/urlencoded 解析）、Readable.toWeb 适配器重复 close controller（只结算一次）、vm context 的 Error 需与宿主隔离（9da90fbb）。SMOKE_ORACLE=1 15 条路由与 Node 一致。"
  source: next-standalone smoke 2026-12-19
  affects: [node-compat-layer]

- time: 2026-12-19T03:14:38
  kind: evidence
  summary: "URL.origin 曾输出 http//host（_protocol 不含冒号），Next middleware redirect 相对化按 origin.length 切出 1/1/about 而 500；已在 polyfill 修正并加 parity（e28ddf4b）。middleware 覆盖扩到 /mw-redirect 与 set-cookie；rewrite 仍不可用：内部代理的客户端不会从 localhost 首个地址 ::1 回退到 IPv4（7c0e8444）。SMOKE_ORACLE=1 16 条路由一致。"
  source: next-standalone smoke 2026-12-19
  affects: [node-compat-layer]

- time: 2026-12-19T03:52:45
  kind: decision
  summary: "HTTP 客户端地址选择：getaddrinfo 双栈时优先 IPv4（qzjs 服务端默认绑 IPv4，localhost 的 ::1 首址必然失败）；只有 AAAA 的名字仍用 IPv6。剩余地址不重试，是 Node autoSelectFamily 尚未补齐的部分。middleware rewrite 因此跑通（bd113a63）。"
  source: next-standalone smoke 2026-12-19
  affects: [node-compat-layer]

- time: 2026-12-19T04:57:17
  kind: evidence
  summary: "模块导出面对照 Node 的巡检方法：逐模块列 Object.keys 差集，只补 Next 产物真实使用的键。本轮证据：undici 解构 events 的 max-listener 静态函数、过滤 crypto.getHashes()；已补齐并加 parity（26a9229a）。"
  source: module surface sweep 2026-12-19
  affects: [node-compat-layer]

- time: 2026-12-24T12:54:19
  kind: decision
  summary: "补边界段：node-compat 不进内核/polyfill/qzvm/wasm guest；登记 examples/node-compat 对 __native__ 的已知越界"
  source: "2026-12-24 边界梳理"
  affects: [node-compat-layer]

- time: 2026-12-24T12:54:19
  kind: decision
  summary: "明确 Node 兼容层边界（不进 qzjs 内核/polyfill/qzvm/wasm guest、非 AOT 目标、只用公开 JS API）；记录 __native__ 依赖为待修偏差"
  source: "2026-12-24 边界梳理"
  affects: [node-compat-layer, qzjs-qzvm-wasm-node-boundary]

- time: 2026-12-27T01:04:01
  kind: decision
  summary: "node-compat 改用纯 JS 虚拟进程系统：process/os/child_process/资源用量/stdio 均为模拟，不读 __native__；child_process 不调用 shell/真实进程，未知命令退出 127；JS 子进程按 Worker 模型承载；builtin-parity 203 匹配 + 6 已知差异。"
  source: "2026-12-24 实现与 parity 验证"
  affects: [node-compat-layer, qzjs-qzvm-wasm-node-boundary]

- time: 2026-12-28T07:54:15
  kind: decision
  summary: "child_process.fork 接入公开 Worker：临时包装脚本提供最小 process.send/message/exit，退出/kill 时 terminate Worker，不可用时回退虚拟 127。修复 PROCESS worker EOF 未删除 workers 表、Worker.terminate 清理顺序与内部懒加载 getter 递归导致的 drain 超时。"
  source: "2026-12-24 实现与冒烟"
  affects: [node-compat-layer, qzjs-qzvm-wasm-node-boundary]
