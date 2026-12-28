---
id: text-decoder-encoding-shim-review
title: "编码支持评审：TextDecoder 现状与 legacy 编码 shim"
category: decision
status: active
tags: [encoding, textdecoder, wintertc, ecma-429, polyfill, shim]
created: "2026-12-24T08:05:25"
updated: "2026-12-24T11:57:09"
---

<!-- compiled_truth -->
# 完整 WHATWG 编码支持（2026-12-24）

状态：**已完成完整 WHATWG Encoding Standard 覆盖**；原“仅 UTF-8/UTF-16 + 可选 windows-1252”的缺口已关闭。

## 结论

1. **实现形态**
   - `src/ext/qz_text_encoding.c` C 原生实现 `TextEncoder`/`TextDecoder`，宿主与 AOT guest 共用；无 JS polyfill/shim 层。
   - 编码数据由 `scripts/gen_text_encoding_tables.py` 从 `https://encoding.spec.whatwg.org/` 的 `encodings.json` 与 `index-*.txt` 生成 `src/ext/qz_text_encoding_tables.h`（40 个编码、228 个标签、34 个索引；含 gb18030 ranges、Big5 32 位索引）。
2. **编码覆盖**
   - 全部 WHATWG 编码：UTF-8、UTF-16LE/BE、全部 legacy 单字节（IBM866、ISO-8859-2/3/4/5/6/7/8/8-I/10/13/14/15/16、KOI8-R/U、macintosh、windows-874、windows-1250..1258、x-mac-cyrillic）、GBK、gb18030（含 4 字节 ranges 与 U+E7C7 特例）、Big5（含指针 1133/1135/1164/1166 的双码点）、EUC-JP（含 JIS0212）、ISO-2022-JP（完整状态机）、Shift_JIS（含 EUDC）、EUC-KR、x-user-defined。
   - `replacement` 标签在 `TextDecoder` 构造时抛 `RangeError`；未知标签同样抛 `RangeError`。
   - `TextEncoder` 按规范只输出 UTF-8。
3. **构建开关**
   - `QZ_WITH_NONUTF_ENCODINGS` 默认 **ON**：构建完整 legacy 编码集。
   - `-DQZ_WITH_NONUTF_ENCODINGS=OFF` 时裁剪全部 legacy 数据表与解码器，只保留 UTF-8/UTF-16；此时不满足完整 WHATWG Encoding（文档需注明）。
   - AOT guest 目标（`src/qzvm/CMakeLists.txt`）同步设为 `QZ_WITH_NONUTF_ENCODINGS=1`。
4. **规范语义**
   - 未知或 `replacement` 标签在构造时抛 `RangeError`。
   - `fatal: true` 对非法序列抛 `TypeError`；非 fatal 替换 U+FFFD。
   - 支持流式 `stream: true` 状态保持、EOF 不完整序列处理、`ignoreBOM`；BOM 只对 UTF-8/UTF-16BE/LE 生效。
   - 支持 ArrayBuffer / SharedArrayBuffer / TypedArray / DataView 输入与 `encodeInto` 语义。

## 验证

- **WPT encoding 套件**（本地临时 runner 跑 `.any.js`）：labels 222、EOF 2、fatal 36、fatal-streaming 8、fatal-single-byte 7168、iso-2022-jp 38、gb18030 275、gbk 82、api-invalid-label 3421、api-replacement-encodings 6、unsupported-encodings 14、textdecoder-streaming 32（含 SharedArrayBuffer；本地以 `new SharedArrayBuffer` 替代 sab.js 的 `WebAssembly.Memory({shared:true,initial:0})` 桩，因 WAMR 要求 initial>=1）、single-byte 168、textdecoder-mistakes 108，全部通过。
- **gtest**：新增 `TextDecoderAllLabels`（222 个有效标签、大小写/空白裁剪、6 个 replacement 标签抛 RangeError）与 `TextDecoderLegacyEncodings`（各 legacy 编码代表字节、流式、fatal、EOF）；`test_polyfill_gtest` 编码相关 8 项全过（含既有 TextDecoderEdgeCases / TextDecoderWindows1252 / EncodeIntoEdgeCases 等）。
- **文档**：`docs/{js-api/encoding.md,guide/build-options.md,architecture/c-js-layering.md}` 及中文对应页更新为完整支持；CI nonutf job 注释同步。

## 限制

- `QZ_WITH_NONUTF_ENCODINGS=OFF` 裁剪构建只支持 UTF-8/UTF-16，属文档化的可选偏离条款；默认构建已满足 WinterTC/ECMA-429 编码要求。

相关页面：[[wintertc-ecma429-coverage]]、[[standard-source-policy]]、[[c-js-layering]]、[[polyfill-bundling-policy]]。


## Timeline

- time: 2026-12-24T08:05:25
  kind: decision
  summary: "Created this page: 编码支持评审：TextDecoder 现状与 legacy 编码 shim"
  source: "2026-12-24 评审会话 + 源码/文档核对"
  affects: [text-decoder-encoding-shim-review]

- time: 2026-12-24T08:05:45
  kind: decision
  summary: "记录 2026-12-24 编码支持评审结论、现状证据与沿用 JS polyfill + 构建开关的 shim 方案"
  source: "2026-12-24 评审会话；核对 src/polyfill/src/text-encoding.js、streams.js、CMakeLists.txt、docs/js-api/encoding.md"
  affects: [text-decoder-encoding-shim-review]

- time: 2026-12-24T10:34:07
  kind: decision
  summary: "实现改为 C 原生 TextEncoder/TextDecoder，移除 JS polyfill；QZ_WITH_NONUTF_ENCODINGS 默认 OFF，仅保留 UTF-8/UTF-16 与可选 windows-1252"
  source: "2026-12-24 用户指示：字符串编码不再实现 JS polyfill/shim，需 C 原生且宏默认关闭"
  affects: [text-decoder-encoding-shim-review]

- time: 2026-12-24T10:34:07
  kind: reversal
  summary: "推翻 JS shim 方案：改为 C 原生实现并删除 text-encoding.js；QZ_WITH_NONUTF_ENCODINGS 默认 OFF 且裁剪非 UTF 解码"
  source: "2026-12-24 用户指示 + 实现"
  affects: [text-decoder-encoding-shim-review]

- time: 2026-12-24T11:29:05
  kind: note
  summary: "Wire WinterTC 编码要求依据：ECMA-429（2025-12 第1版）第2/5/5.1条要求 TextDecoder/TextDecoderStream/TextEncoder/TextEncoderStream 按 WHATWG Encoding 规范实现；WHATWG Encoding §4.2 要求支持全部列出编码/标签且不得支持其他标签，TextDecoder 构造对未知或 replacement 标签抛 RangeError；技术/结构原因偏离须提供明确文档，含解释与影响。"
  source: "2026-12-24 核查 ECMA-429 PDF 与 WHATWG Encoding 规范"
  affects: [text-decoder-encoding-shim-review, wintertc-ecma429-coverage]

- time: 2026-12-24T11:57:09
  kind: decision
  summary: "完整 WHATWG Encoding Standard 已用 C 原生实现：默认启用全部 legacy 编码与标签，replacement/未知标签抛 RangeError"
  source: "2026-12-24 完整编码实现；scripts/gen_text_encoding_tables.py + src/ext/qz_text_encoding_tables.h + WPT/gtest 验证"
  affects: [text-decoder-encoding-shim-review]

- time: 2026-12-24T11:57:09
  kind: decision
  summary: "完成完整 WHATWG Encoding 原生实现：生成 34 个索引/228 标签表，支持全部 legacy 单字节与多字节编码，QZ_WITH_NONUTF_ENCODINGS 默认 ON；WPT encoding 套件与新增 gtest 通过"
  source: "2026-12-24 实现与验证"
  affects: [text-decoder-encoding-shim-review, wintertc-ecma429-coverage]
