---
id: async-context-propagation
title: "异步上下文传播：promise reaction 与 microtask 携带 context"
category: decision
status: active
tags: [quickjs, async_hooks, AsyncLocalStorage, promise, engine]
created: "2026-12-15T08:32:09"
updated: "2026-12-17T10:40:22"
---

<!-- compiled_truth -->
需求：Next 的 AsyncLocalStorage 必须在 await 之后看到续体注册时的 store。JS 层近似（run 保持到 promise 结束、全局栈兜底）满足不了 Next 的 workStore/workUnit 不变量，用户裁决上引擎级方案。

机制（quickjs-ng）：promise reaction job 与 queueMicrotask job 在入队时捕获当前 async context，执行时保存、设置、恢复。context 是一个 JS 值，存在 global 对象的非枚举槽里（GC 可见）；对应的 atom 存在 JSRuntime。镜像为 deps/quickjs-ng-async-context.patch。

qzjs 公开 API：qzjs.asyncContext.get() / set(value)（polyfill 包装 pal.asyncContextGet/Set）。

兼容层：AsyncLocalStorage 建在 qzjs.asyncContext 上。context 是按实例 id 存 store 的普通对象，run 时 clone-on-write 并设置，同步返回后恢复；续体在注册时捕获 context，因此并发请求互不串。宿主没有 asyncContext 时退回单 store 近似。

验证：test_polyfill_gtest 的 AsyncContextAcrossPromiseAndMicrotask（两个 then 各自看到注册时 context，microtask 同理）；并发 ALS.run 的 store 在 await 后各自正确。

边界：定时器回调尚未由引擎携带 context（setImmediate 在兼容层手动捕获）；没有 async_hooks 的 resource/id 语义。


## Timeline

- time: 2026-12-15T08:32:09
  kind: decision
  summary: "Created this page: 异步上下文传播：promise reaction 与 microtask 携带 context"
  source: user decision 2026-12-15
  affects: [async-context-propagation]

- time: 2026-12-15T08:32:09
  kind: decision
  summary: Record the engine-level async context design
  source: user decision 2026-12-15
  affects: [async-context-propagation]

- time: 2026-12-15T08:32:09
  kind: decision
  summary: Engine-level async context implemented in quickjs-ng promise reactions and microtasks
  source: user decision 2026-12-15
  affects: [async-context-propagation]

- time: 2026-12-17T10:40:22
  kind: note
  summary: "The 6-arg promise reaction job left the renamed impl's upstream assert(argc == 5) stale. Asserts are compiled out in Release, so only Debug test builds aborted -- on the first promise reaction (test_polyfill_gtest died in PolyfillTest.Timer). Fixed in deps/quickjs-ng-async-context.patch (assert 6). Lesson: arg-count drift in engine patches is only visible in Debug builds; Release green proves nothing about asserts."
  source: "agent session 2026-12-17, main tree"
  affects: [async-context-propagation]
