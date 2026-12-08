---
id: ast-fragment-split
title: "AST 驱动的 wasm/interp 片段拆分（替代手工 @qz-pure 标注）"
category: decision
status: active
tags: [aot, ast, interp, decision]
created: "2026-12-08T09:31:31"
updated: "2026-12-08T09:31:31"
---

<!-- compiled_truth -->
# AST 驱动的 wasm/interp 片段拆分

## 裁决（2026-11-26 用户）

禁止 `// @qz-pure` 手工标注。哪些函数与调用可进 wasm，必须由编译器对 AST 自动分析得出，不依赖开发者写注释。

**术语澄清（2026-11-26 用户）**：「自动重写等价函数调用」指**函数拆分**——AST 把一个函数拆成可被 wasm 化的片段与回落 JS 解释的片段，并在边界上重写调用；不是循环不变调用外提，也不是传递纯度闭包。已落地的 pure-hoist 外提与不动点纯度属于外围优化，不是拆分本体。

## 要做的三件事

1. **AST 分析**：在 compile-ts 收集阶段识别纯计算函数与纯子树。判据覆盖确定性、无副作用、不触碰可变模块状态；不保留「标注者保证全函数性」这类约定。
2. **重写等价函数调用**：把分析认定为等价的调用改写成可在 wasm 内直接执行的形态，避免跨界与挂起。
3. **拆分函数片段**：纯计算子树编 wasm，含挂起、副作用或共享状态的片段回落 JS 解释。衔接复用既有 `extractFragments`（M7 num 片段）、`modInterpBindings` 与 `interp_fn_value` 通道，不新造跨档机制。

## 作废

- `// @qz-pure` 标注、`verifyPure` 的标注契约、`QZ_NO_LICM` 作为标注机制的 A/B 开关。
- `licm.js` 的「只有带标注的函数才外提」前提。调用外提若有保留价值，须改为 AST 自动判定后的副产物。

## 待定义

- 「等价调用」的判据与反例：写参数属性、写模块级变量、共享状态双份触碰三类必须被拒。
- 片段边界、跨片段句柄传递、共享状态只读例外。
- 验证载体：zod 真实负载 + 47 corpus 0 diff + shared-state clash 闸门；先在 checks/schemas 案例上验。



## 第一片已落地（2026-11-26，PR #59 / run 45758538373）

`emit/pure-hoist.js` 取代标注版 licm.js：`verifyPure` 对 AST 自动判定（不写形参/属性/模块状态，无 throw/try/await/yield/new/delete，只调白名单纯函数），循环不变调用外提仍服务于 M7 的 num 片段抽取；含挂起/副作用的片段继续走 modInterpBindings / interp_fn_value 回落。`@qz-pure`、`verifyPure` 标注契约、`QZ_NO_LICM` 已从 master 删除（PR #57）。

效果证据：删标注后 validationWork 曾回退成负优化（run 45753876574，WAMR-AOT 7.851ms vs qzjs-interp 4.066ms = 0.52×），按硬约束回退 interp（PR #58）；AST 自动判定上线后恢复正优化（run 45758538373，validationWork 回到 tagged 模式，WAMR-AOT 0.058ms、qzjs-interp 4.082ms、check 30000 一致）。Tier E 同轮 check 796621 三档一致。本机 test_aot ALL PASS（含去掉标注后的四个反例断言）。

尚未做：「重写等价函数调用」的更广形态与更细的 wasm/interp 片段边界，仍按本页待定义清单推进。



## 正确性补口（2026-11-26，PR #60 / run 45762080569）

自动判定上线后发现缺口：旧 verifyPure 只拒绝写模块变量，不拒绝读。手工标注时代由标注者负责，自动判定必须机器排除——循环里逐轮变化的模块状态被当纯函数外提会静默错值。`verifyPure(fn, mutableMods)` 现在拒绝值位置的模块可变名（属性名/声明名/形参名不算读），`compile-ts.js` 传入已算出的 `mutableModNames`。新增反例：只读 `let gstate` 的函数不得外提，n=3 期望 6（外提会错成 3），test_aot ALL PASS。

CI run 45762080569：validationWork 仍为正优化（WAMR-AOT 0.051ms vs qzjs-interp 5.229ms，check 30000 一致），Tier E check 796621 三档一致。补口未伤及现有收益。



## 更广的等价调用重写（2026-11-26，PR #61 / run 45767886310）

自动纯度判定原先只认 `Math.*` / 字符串白名单，调用模块内另一个纯函数会被判非纯，无法外提。`verifyPure` 增加 `allowedCalls`：调用已证明纯的模块内函数也算纯；`hoistPureCalls` 用不动点逐轮扩充纯集合。递归/互递归不会被收（自身不在已证明集合里），保守拒绝。模块状态读/写、throw 等判据不变。

`test_aot.js` 增加传递纯调用链反例（`pureChain` 调 `pureInc`，n=3 期望 24）。本机 ALL PASS。CI run 45767886310：validationWork 仍正优化（WAMR-AOT 0.058ms vs qzjs-interp 6.517ms，check 30000 一致），Tier E check 796621 三档一致。PR 的 test262 检查首次失败于 ccache apt 包缺失（基础设施），重跑通过后合并。


## Timeline

- time: 2026-12-08T09:31:31
  kind: decision
  summary: "Created this page: AST 驱动的 wasm/interp 片段拆分（替代手工 @qz-pure 标注）"
  source: imported from fix/aot-perf-wasmmerge
  affects: [ast-fragment-split]

- time: 2026-12-08T09:31:31
  kind: decision
  summary: Imported compiled truth from fix/aot-perf-wasmmerge
  source: import from fix/aot-perf-wasmmerge
  affects: [ast-fragment-split]

- time: 2026-12-08T09:31:31
  kind: decision
  summary: "用户裁决：禁止手工 @qz-pure 标注，改由 AST 自动分析驱动等价调用重写与 wasm/interp 片段拆分。"
  source: "imported; original time 2026-11-26 11:56:59; original source: 2026-11-26 用户裁决：不要使用 @qz-pure 手工标注 / 通过 AST 分析重写等价函数调用并拆分片段"
  affects: [ast-fragment-split]

- time: 2026-12-08T09:31:31
  kind: decision
  summary: "第一片落地：pure-hoist.js 用 AST 自动纯度判定替代 @qz-pure 标注；validationWork 从负优化回到正优化，run 45758538373 三档 check 一致。"
  source: "imported; original time 2026-11-26 13:09:52; original source: PR #57/#58/#59；CI run 45753876574 / 45758538373"
  affects: [ast-fragment-split]

- time: 2026-12-08T09:31:31
  kind: evidence
  summary: "AST 自动纯度判定上线后，validationWork 回到 tagged 且 WAMR-AOT 0.058ms（qzjs-interp 4.082ms，check 30000 一致）；Tier E check 796621 一致。标注版全部删除，test_aot 去标注反例 ALL PASS。"
  source: "imported; original time 2026-11-26 13:09:52; original source: CI run 45758538373 artifact perf-wamr.txt / perf-polyfill-all.txt"
  affects: [ast-fragment-split, aot-roadmap]

- time: 2026-12-08T09:31:31
  kind: decision
  summary: "补正确性口：AST 自动纯度拒绝读模块可变状态（属性名/声明名/形参名不算读），新增反例；run 45762080569 验证收益未回退。"
  source: "imported; original time 2026-11-26 13:43:02; original source: PR #60；CI run 45762080569"
  affects: [ast-fragment-split]

- time: 2026-12-08T09:31:31
  kind: evidence
  summary: "共享状态读拒绝落地：verifyPure 接 mutableMods，test_aot 新增只读模块可变状态反例（n=3 期望 6）。run 45762080569 validationWork WAMR-AOT 0.051ms vs interp 5.229ms、check 30000；Tier E 796621 一致。"
  source: "imported; original time 2026-11-26 13:43:02; original source: CI run 45762080569 artifact; PR #60"
  affects: [ast-fragment-split, aot-roadmap]

- time: 2026-12-08T09:31:31
  kind: decision
  summary: "等价调用重写扩到传递纯：不动点扩充纯函数集合，递归/互递归保守拒绝；test_aot 新反例，run 45767886310 收益与 check 未回退。"
  source: "imported; original time 2026-11-26 14:35:48; original source: PR #61；CI run 45767886310"
  affects: [ast-fragment-split]

- time: 2026-12-08T09:31:31
  kind: evidence
  summary: "传递纯不动点落地：纯函数可调用已证明纯的模块内函数，递归/互递归仍拒。run 45767886310 validationWork WAMR-AOT 0.058ms vs interp 6.517ms、check 30000；Tier E 796621 一致。"
  source: "imported; original time 2026-11-26 14:35:48; original source: CI run 45767886310 artifact; PR #61"
  affects: [ast-fragment-split, aot-roadmap]

- time: 2026-12-08T09:31:31
  kind: decision
  summary: "术语澄清：用户说的『自动重写等价函数调用』指函数拆分——AST 把函数拆成 wasm 片段与回落 JS 解释的片段；已做的循环外提与传递纯度是外围优化，不是拆分本体。"
  source: "imported; original time 2026-11-26 15:01:17; original source: 2026-11-26 用户澄清"
  affects: [ast-fragment-split]

- time: 2026-12-08T09:31:31
  kind: decision
  summary: "澄清目标机制：函数拆分（wasm 片段 + 回落 JS 解释片段），边界上重写调用。此前实现的 LICM 外提与传递纯度不算达成该目标，后续按拆分本体推进。"
  source: "imported; original time 2026-11-26 15:01:17; original source: 2026-11-26 用户澄清"
  affects: [ast-fragment-split, aot-roadmap]
