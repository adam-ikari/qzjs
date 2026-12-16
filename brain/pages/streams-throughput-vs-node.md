---
id: streams-throughput-vs-node
title: "Streams 吞吐 vs Node 的差距定位：wsp 的 promise 链，非 qzjs 自身 bug"
category: finding
status: active
tags: [streams, web-streams-polyfill, performance, benchmark]
created: "2026-12-16T08:50:00"
updated: "2026-12-16T08:50:00"
---

<!-- compiled_truth -->
**结论：非 qzjs 自身 bug。** qzjs 的 streams 实现委托 web-streams-polyfill@4.3.0（wsp），
`pipeThrough(new TransformStream())` 这条路径在 QuickJS 上吞吐约为 Node 的 1/8，原因是 wsp
内部为每个 chunk 串起多层 promise/microtask，而 QuickJS 的微任务与 promise 开销显著高于 V8。
不在可安全提交的修复范围内（需改 OSS 库用法或引擎），记录备查。

**测量（同一机器、同一脚本，`--iters 0.5`，64 KiB chunk × 64 MiB）：**

- `test/bench_js_api.mjs --mode streams`：
  - qzjs：`pipe_mbs 2012.8`，`tee_mbs 2767.6`
  - node：`pipe_mbs 20678.3`，`tee_mbs 26183.1`
- 裸 reader（无 TransformStream）：qzjs 约 5894 MB/s（已接近 node 的 6363 MB/s）。
- `pipeThrough(new TransformStream())` + reader：qzjs 约 1783 MB/s，预热 3 次无提升；
  node 4.7 → 24.4 GB/s（JIT 预热后大幅上升）。
- 1 KiB 分块 per-chunk 成本（64 MiB）：qzjs 763 ms，node 52 ms。
- 原始循环基线：3M 次 `for` 循环 qzjs 169 ms vs node 23 ms；1024 次 promise 链跳转
  qzjs 2.6 ms vs node 0.4 ms。

**定位方法：** 把基准逐层拆开（裸 reader → pipeTo → pipeThrough+read）后，差距只在
经过 wsp 的 TransformStream/pipe 路径时出现，裸 reader 与 qzjs 自研部分不慢；
node 侧同一 wsp 路径在预热后大幅加速，说明差距来自 JS 引擎执行 wsp 的 promise 链
的常数因子，而不是 qzjs 的实现错误。

**边界：** 这是记录型发现，不是修复计划。若将来要追，先考虑引擎层面的 promise 性能
或更轻的流消费方式（例如避免 TransformStream 中转），而不是改 wsp。
