---
id: wintertc-ecma429-coverage
title: "ECMA-429 (Minimum common web API) 覆盖矩阵盘点 + 缺口测试"
category: decision
status: active
tags: [wintertc, ecma-429, coverage, gtest, streams]
created: "2026-08-27T09:54:25"
updated: "2026-12-24T11:57:24"
---

<!-- compiled_truth -->
## 结论
对 **ECMA-429（ECMA TC55 WinterTC Minimum common web API，2025 snapshot）** 全量接口/方法逐项盘点 qzjs 的**实现**与**gtest 覆盖**。全部必选接口表面已暴露；9 处"已实现但无测试"的规范表面补齐 gtest；并暴露/修复 1 个真实规范违例（TransformStream flush 不关闭 readable，第三次 read() 永久挂起）。

**2026-12-24 更新**：Encoding 已补齐为完整 WHATWG Encoding Standard 实现——`QZ_WITH_NONUTF_ENCODINGS` 默认 ON，支持全部 legacy 单字节与多字节编码及 228 个标签；`replacement`/未知标签在构造时抛 `RangeError`；`-DQZ_WITH_NONUTF_ENCODINGS=OFF` 是可选的裁剪（仅 UTF-8/UTF-16）。详见 [[text-decoder-encoding-shim-review]]。

## 盘点范围
基准 = ECMA-429 官方规范（ecma-international.org，2025-12 第 1 版）+ WinterCG proposal 草稿。盘点对象 = polyfill/src/*.js 各模块 + 原生扩展（WASM/compress/crypto）；测试覆盖 = test/*_gtest.cpp + test_httpserver_e2e.py。

## 覆盖矩阵（ECMA-429 5.1 Common interfaces，接口已暴露）

| 规范出处 | 接口 | 实现 | gtest 覆盖 |
|---|---|---|---|
| DOM | AbortController / AbortSignal / Event / EventTarget | ✅ abort.js / event-target.js | ✅ AbortSignalStatic / EventTargetEdgeCases+Advanced |
| HTML | CustomEvent | ✅ event-target.js | ✅ 新增 Ecma429CustomEvent |
| HTML | ErrorEvent / PromiseRejectionEvent | ✅ error-events.js | ✅ ErrorEventAndEvent / 新增 Ecma429PromiseRejectionEvent |
| HTML | MessageChannel / MessageEvent / MessagePort | ✅ message-channel.js | ✅ 新增 MessageChannelMessaging / worker transfer 13 例 |
| WebIDL | DOMException | ✅ abort.js | ✅ DomException |
| Fetch | Headers / Request / Response | ✅ fetch.js | ✅ HeadersEdgeCases / FetchRequestOptions |
| XHR | FormData | ✅ blob-file-formdata.js | ✅ FormData（append/get/getAll/has/set/delete/forEach/Blob 文件名） |
| File | Blob / File | ✅ blob-file-formdata.js | ✅ BlobEdgeCases |
| Compression | CompressionStream / DecompressionStream | ✅ streams.js（pal.nativeCompress miniz） | ✅ test_compress_gtest + test_compress_consistency_gtest 18 例 |
| Streams | ReadableStream / ReadableStreamBYOBReader / ReadableStreamBYOBRequest / ReadableByteStreamController / ReadableStreamDefaultController / ReadableStreamDefaultReader / WritableStream / WritableStreamDefaultController / WritableStreamDefaultWriter / TransformStream / TransformStreamDefaultController / ByteLengthQueuingStrategy / CountQueuingStrategy | ✅ streams.js（17 个全导出） | ✅ BYOB 5 例 + pipe/tee/releaseLock 8 例 + 新增 TransformStreamApi + QueuingStrategies |
| Encoding | TextDecoder / TextDecoderStream / TextEncoder / TextEncoderStream | ✅ 原生 C 完整 WHATWG 编码集（`src/ext/qz_text_encoding.c`；默认 ON，宏 OFF 裁剪为 UTF-8/UTF-16） | ✅ TextDecoderAllLabels / TextDecoderLegacyEncodings + 既有用例（WPT encoding 套件本地验证通过） |
| URL | URL / URLSearchParams | ✅ url.js | ✅ Url / UrlSearchParamsEdgeCases+Boundary |
| URLPattern | URLPattern | ✅ url-pattern.js | ✅ UrlPatternBasic+Modifiers |
| WebCrypto | Crypto / CryptoKey / SubtleCrypto | ✅ crypto.js / crypto-subtle.js | ✅ CryptoGlobals / test_crypto_subtle_gtest 15 例 |
| HR-Time | Performance | ✅ performance.js | ✅ PerformanceApi / PerformanceGlobals / PerformanceObserver |
| WASM | WebAssembly.{Global,Instance,Memory,Module,Table,Tag,Exception,CompileError,LinkError,RuntimeError} | ✅ 原生 WAMR/wasm3 | ✅ test_wasm_streaming_gtest |

## Encoding 合规状态（2026-12-24 更新）
- 默认构建（`QZ_WITH_NONUTF_ENCODINGS=ON`）：实现 WHATWG Encoding Standard 全部编码与标签（UTF-8、UTF-16LE/BE、legacy 单字节、GBK/gb18030、Big5、EUC-JP、ISO-2022-JP、Shift_JIS、EUC-KR、x-user-defined）。
- `replacement` 标签构造时抛 `RangeError`；原“未知标签非 fatal 回退 UTF-8”偏差已修复。
- `-DQZ_WITH_NONUTF_ENCODINGS=OFF` 只保留 UTF-8/UTF-16，是文档化的可选裁剪偏离（见 `docs/js-api/encoding.md`）。

## 覆盖矩阵（ECMA-429 5.2 Common methods/properties，接口已暴露）

| 方法/属性 | 实现 | gtest 覆盖 |
|---|---|---|
| atob / btoa | ✅ | ✅ BtoaAtobEdgeCases |
| clearTimeout / clearInterval / setTimeout / setInterval | ✅ timers.js | ✅ Timer |
| navigator.userAgent | ✅ navigator.js | ✅ RandomUuidAndNavigator |
| onerror / onunhandledrejection / onrejectionhandled | ✅ navigator.js（defineProperty 接线） | ✅ **新增 GlobalErrorHandlerProperties** |
| queueMicrotask | ✅ index.js | ✅ QueueMicrotask |
| reportError / self | ✅ navigator.js | ✅ **新增 GlobalErrorHandlerProperties** |
| structuredClone | ✅ structured-clone.js | ✅ StructuredCloneTransfer* + DeepTypes |
| fetch / console / crypto / performance | ✅ | ✅ Fetch / Console / CryptoGlobals / PerformanceApi |

## 超出 ECMA-429 的项目扩展（均有 e2e/gtest）
fetch 重定向+流式 body、timers、fs（qzjs.fs）、storage、URLPattern、abort、BroadcastChannel、CacheStorage、EventSource(SSE)、WebSocket（RFC 7692）、serve() HTTP/WS 服务器、Web Workers 多线程、软挂起/多上下文。

## 缺口测试（本盘点新增 9 个，全部通过，polyfill 60/60）
1. **Ecma429CustomEvent** — detail 透传 / 默认 null / 继承 Event
2. **Ecma429PromiseRejectionEvent** — promise/reason / unhandledrejection cancelable=true
3. **GlobalErrorHandlerProperties** — onerror/onunhandledrejection/onrejectionhandled 接线 + reportError 分发 + self===globalThis
4. **TextEncoderStreamApi** — 字符串→UTF-8 字节流往返
5. **QueuingStrategies** — ByteLength/Count highWaterMark + size()
6. **TransformStreamApi** — transform 映射 + flush 回调 + drain 后 done
7. **BroadcastChannelCloneIsolation** — 自收不投递 / postMessage 快照隔离
8. **CacheStorageExtended** — caches.has/keys/delete 生命周期 + matchAll/keys/delete + put 非 Response 拒 TypeError + match 未命中 undefined + 两次 match 独立 clone
9. **MessageChannelMessaging** — onmessage 自动 start / 排队 start() 冲刷 / close 后不投递

## 暴露并修复的真实 bug
**TransformStream（streams.js）**：close 处理器存在 `flush` 时直接返回 `flush(tsController)` 结果，**从不调用 `tsController.terminate()`** —— readable 侧永不关闭，队列 drain 后第三次 read() 永久挂起（规范要求 flush 完成后必须 close readable）。修复：await flush 结果（兼容异步 flush）后 terminate。
验证：新增 TransformStreamApi 测试 + 全量 polyfill 60/60 通过。

## 已知预存问题（与本盘点无关）
- **test_compress_gtest flaky（已解决，2026-09-01）**：Gzip1_3KB 在整包 ctest 下偶发失败 / 单跑偶发挂起（>120s）。根因是 `test_host.h` poll 预算记账缺陷（单次 eval 超时 3s 只计 25ms 预算，5s 名义预算放大成 ~10 分钟重试），已修（CHANGELOG [Unreleased] Fixed）。
- **EventSource 连接无法在 mock_libuv 离线测试**：gtest 仅验证 API 表面（已注明），SSE 解析/重连逻辑待网络 mock 或 e2e 覆盖。
- **build_wasm3/qzjs CLI 存在 `free(): invalid pointer` 崩溃**：疑似该构建配置问题，与本次改动无关。


## Timeline

- time: 2026-08-27T09:54:25
  kind: decision
  summary: "Created this page: ECMA-429 (Minimum common web API) 覆盖矩阵盘点 + 缺口测试"
  source: audit session
  affects: [wintertc-ecma429-coverage]

- time: 2026-08-27T09:54:42
  kind: decision
  summary: "ECMA-429 全接口盘点完成：全实现；新增 9 个缺口 gtest（polyfill 60/60 通过）；修复 TransformStream flush 不关闭 readable 的真实规范违例；记录 test_compress_gtest 预存 flaky"
  source: audit session
  affects: [wintertc-ecma429-coverage]

- time: 2026-12-24T08:06:11
  kind: decision
  summary: "修正 Encoding 覆盖结论：接口已暴露但 TextDecoder 只实现 UTF-8 + 可选 windows-1252，并存在未知标签回退偏差；链接编码评审页"
  source: "2026-12-24 编码支持评审；见 text-decoder-encoding-shim-review"
  affects: [wintertc-ecma429-coverage]

- time: 2026-12-24T08:06:11
  kind: reversal
  summary: "Overturn 'Encoding 全实现'：TextDecoder 仅 UTF-8 + 可选 windows-1252，未知标签非 fatal 回退 UTF-8 违反 WHATWG；非完整 Encoding 实现，详见 [[text-decoder-encoding-shim-review]]"
  source: "2026-12-24 编码支持评审"
  affects: [text-decoder-encoding-shim-review]

- time: 2026-12-24T10:34:07
  kind: note
  summary: "TextEncoder/TextDecoder 改为 C 原生并支持 UTF-16LE/BE/可选 windows-1252；未知标签已改为 RangeError；完整 legacy 编码仍缺"
  source: "2026-12-24 实现同步"
  affects: [wintertc-ecma429-coverage, text-decoder-encoding-shim-review]

- time: 2026-12-24T11:57:24
  kind: decision
  summary: "Encoding 覆盖修正：默认完整 WHATWG 编码集，WPT + gtest 验证通过；OFF 宏裁剪为文档化偏离"
  source: "2026-12-24 完整编码实现同步"
  affects: [wintertc-ecma429-coverage]

- time: 2026-12-24T11:57:24
  kind: decision
  summary: "Encoding 缺口关闭：C 原生实现全部 WHATWG 编码与标签，QZ_WITH_NONUTF_ENCODINGS 默认 ON；新增 TextDecoderAllLabels/TextDecoderLegacyEncodings gtest，WPT encoding 套件通过"
  source: "2026-12-24 实现与验证"
  affects: [wintertc-ecma429-coverage, text-decoder-encoding-shim-review]
