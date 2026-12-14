---
id: node-compat-layer
title: "Node 兼容层：只用 qzjs JS API，不加载原生 addon"
category: decision
status: active
tags: [node, compat, next, abi]
created: "2026-12-14T14:28:50"
updated: "2026-12-14T14:28:50"
---

<!-- compiled_truth -->
兼容层是 qzjs 之上的可替换消费者，只用 qzjs 的 JS API（qzjs.*、navigator、fetch/serve、sqlite、Worker、W3C fs），不用内部头文件，不进入内核。

不提供加载 .so/.node 的 API：原生 addon 依赖平台与架构，违反跨平台定位。N-API 是 C ABI，在只有 JS API 的公开面上无法实现，不在兼容层范围。require(".node") 必须响亮失败（ERR_DLOPEN_FAILED）。V8/NAN addon、inspector、vm 的 V8 专属行为、v8 堆统计同样不支持。

验收目标是 examples/next-app（真实 Next 工程）。对 Next 工程的最小修改：next.config.mjs 设 output:"standalone" 与 images:{unoptimized:true}，消除运行期 sharp。next build 仍在 Node 执行；运行期由 qzjs 承担，.next/standalone/server.js 是纯 JS，产物无 .node 文件。

方法：esbuild 预打包 server.js（--external:node:*）得到静态依赖清单，在 qzjs 上跑同一产物，第一处失败即下一个实现项，逐项补齐并用同一产物回归。文档见 docs/dev/node-compat.md。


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
