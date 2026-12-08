---
id: ts-bytecode-aot-bundle
title: "实验方向：qzjs 解析 TS → 字节码 → 字节码 AOT 为 wasm + 回落字节码与引擎捆绑"
category: concept
status: draft
tags: [aot, bytecode, ts, experiment]
created: "2026-12-08T09:31:31"
updated: "2026-12-08T09:31:32"
---

<!-- compiled_truth -->
# 实验方向：TS → 字节码 → AOT wasm + 回落字节码捆绑引擎

## 设想（用户 2026-11-26）

qzjs 直接支持 TS 解析；TS 先解析成 qzjs 字节码；字节码经 AOT 转成 wasm；发行时把 **AOT wasm + fallthrough 的字节码 + qzjs 引擎** 捆绑在一起。字节码作为唯一中间表示，AOT 产物与解释器回退同源。

**用户补充的核心机制**：TS 类型信息随字节码保留 → 带类型的字节码能方便地区分纯数值路径 → 纯路径翻 wasm，其余留 fallthrough 字节码，实现「纯路径拆分」。这比 AST 侧猜纯度更直接：类型标注已经在 IR 里。

## 与现状的关系

- 现状主线是 `emitter.js`：TS AST → wasm（自研编译器），产物 glue.js + .wasm + .aot + 字节码 + 引擎。字节码与 AOT 不是同一 IR 的上下游。
- 可复用：`src/polyfill/build.js` 已用 esbuild + qjsc 产出 QuickJS 字节码 C 数组；`libqzvm.wasm` 已把 QuickJS 解释器编进 wasm（in-module M1–M6）；WAMR/wamrc AOT 与 `modInterpBindings` / `interp_fn_value` 跨档通道；新合并的 `__wasmCall` 桥。
- 需新建：qzjs 侧的 TS 解析入口；**字节码→wasm 的 AOT 后端**（现无此编译器，AST→wasm 不能直接套）；AOT 与回落字节码之间的片段边界判据（与 ast-fragment-split 同一问题）。

## 硬约束

- 字节码永不独立发行，必须与生成它的引擎版本绑定；捆绑形态满足这条，但不能拆开发。
- AOT 与解释器必须可观察语义一致（100% 兼容优先）；fallthrough 字节码是正确性兜底，不是补丁。
- qzjs 内置 WAMR 的 JIT 关闭（只 Fast Interp + AOT）；「运行时 JIT 字节码」这条对 qzjs 不成立。
- 不碰 wasi/ABI 承诺；对外仍是 WinterTC + W3C + 类 node API。

## 动手前要答

1. TS 解析落在 qzjs 构建期还是运行期？字节码格式用 QuickJS 现有格式还是新定义？
2. 字节码→wasm 的最小可行后端是什么（按 opcode 逐条翻译 / 先翻译热片段 / 借现有 AST→wasm 生成器）？
3. fallthrough 边界如何判定，才能既保 100% 语义又拿到加速？与 ast-fragment-split 是否合并为同一个机制。
4. 体积预算：wasm + 字节码 + 引擎同时捆绑是否超 G3（≤10%）—— zod 实测已 +309%，需要独立口径。



## 快速可行性判断（2026-11-26，推断，未做实验）

**结论：方向可行，但最小验证不该先改字节码格式。**

- 可行依据：qzjs 已经 patch quickjs-ng，字节码格式不是外部 ABI（脑页 release-artifact-topology 的字节码-引擎绑定约束正好允许引擎侧扩展）；qzvm 已有 tagged 值模型与 qz.* 原语通道；`interp_fn_value`/`call_value` 与 `__wasmCall` 桥已覆盖 wasm↔解释器双向边界。
- 主要工作量：类型信息如何落进字节码（自定义 opcode / side table / 改 qjsc）；字节码 opcode → wasm 的翻译器（栈机到栈机，纯数值子集可逐条翻）。
- 最便宜的验证：不改 quickjs-ng，用 **side table** 记录「TS AST 节点 ↔ 字节码偏移 ↔ 类型/纯度」，只翻一个数值循环到 wasm，CI 对比 check 一致 + p50。若这个垂直切片成立，再谈改字节码格式。
- 风险面：AST 节点到字节码偏移的映射可能不稳（qjsc 优化会合并/重排）；fallthrough 体积与 G3（已 +309%）叠加；100% 兼容仍需 47 corpus + test262 闸门。



## 实验结论（2026-11-26，bench/bytecode-aot）

用户命题「bytecode 拆分可以避免证明函数等价」**已验证成立**（单函数窄子集）：

- 用 debug 版 quickjs-ng（ENABLE_DUMPS）导出真实 `work()` 字节码：循环区间 32 条 opcode。
- 按 opcode 名把其中 27 条机械映射到 wasm（5 条 `dup`/`drop`/`set_loc_uninitialized` 无栈效应）；`mod` 因 wasm MVP 无 `f64.rem` 展开成 4 条指令。wasm 片段 174 字节。
- 尾部 `get_length`/`add` 仍由 qzjs 解释执行，`s` 从 wasm 片段交接；qzjs 中逐点对比原函数与拆分路径，7 个 N（含 20000）全一致，`EQUIVALENCE PASS`。
- **关键**：wasm 片段从字节码 opcode 生成，不从 TS/AST 生成。正确性义务从「wasm ≡ JS 函数语义（全函数）」降为「wasm 实现这几条 opcode（局部机械映射）」，无需证明函数等价。

**未验证的部分**：类型信息仍来自源码而非字节码；纯区间是靠 opcode 形状（`13:` + `goto8`）定位的，没有用 TS 类型标注驱动边界；opcode 子集很窄。下一步若要完整化，需做「类型/纯度标注挂到字节码偏移」与更广 opcode 覆盖。



## CI 性能结论（2026-11-26，run 45795490997；推翻 run 45790737795 的 1.03×）

此前 1.03× 是**测量方式错误**：裸 wasm 字节在 qzjs 里走 WAMR Fast Interp（qzjs 的 JIT 关闭），等于两个解释器相比。PR #65 用 wamrc 把 wasm 片段预编成 .aot（660 字节），instantiate 传 `{aot}` 走 AOT 加载。

修正后 Tier G 实测（qzjs runner，N=1000000，7 reps 取 p50）：原函数 qzjs 字节码解释 71ms，wasm AOT 纯区间 + qzjs 字节码尾部 9ms，**speedup 7.89×**。EQUIVALENCE PASS。

结论：**等价义务降低已证实；性能收益也已证实**（7.89×）。同轮 Tier E 整 kernel wasm2c 35.67×，差距来自边界交接与 opcode 覆盖，不否定本路径。



## ES2023 / TS 直接加速验证（2026-11-26，run 45822741871，PR #66/#67）

6 个带类型标注的 TS 用例（含 ES2023 语法）：classfields、destructuring、nullish、optional chaining、#private、循环内 ??=。链路全自动：TS → transpile → qzjs 字节码 dump → 纯数值循环 opcode → wasm AOT → 其余字节码解释，无人工标注。

结果：**5 PASS / 1 NOT-APPLICABLE**。PASS 的五档 p50 37–38ms → 8ms，speedup 4.63–4.75×；EQUIVALENCE PASS。`??=` 在循环内引入 `is_undefined_or_null`，mapper 显式拒绝（NOT-APPLICABLE），没有静默生成错值。

结论：**ES2023 语法在纯数值核之外时，TS 代码可直接加速**；语法进入循环体则需要扩充 opcode 映射，当前实现 fail-closed。Tier G 同轮 4.75×（上一轮 7.89×），跨 run 波动明显，引用数字带 run id。



## 字节码 side table 已落地（2026-11-27，PR #68）

qzjs 字节码现在能携带 TS 标注：`engine-qz-annotations.patch`（QZVM_PATCHES #4）给 `JSFunctionBytecode` 加 `qz_annot`/`qz_annot_len`，序列化 flag 加一位，reader 校验长度，free 路径释放；公开 C API `JS_SetFunctionAnnotation` / `JS_GetFunctionAnnotation` / `JS_GetFunctionBytecodeValue`（兼容 FUNCTION_BYTECODE 标签与字节码函数对象）。`bench/bytecode-aot/annotate.c` 为构建期注入器，本机实测 103 字节标注随 523 字节字节码完整往返（ROUNDTRIP OK）；CI 32 项全绿（patch 在全新构建中干净应用）。

**未接入**：qjsc 从 TS 标注自动生成 side table 尚未做；AOT 拆分的边界仍靠源码类型 + opcode 形状定位。下一步把两者串起来。


## Timeline

- time: 2026-12-08T09:31:31
  kind: decision
  summary: "Created this page: 实验方向：qzjs 解析 TS → 字节码 → 字节码 AOT 为 wasm + 回落字节码与引擎捆绑"
  source: imported from fix/aot-perf-wasmmerge
  affects: [ts-bytecode-aot-bundle]

- time: 2026-12-08T09:31:31
  kind: decision
  summary: Imported compiled truth from fix/aot-perf-wasmmerge
  source: import from fix/aot-perf-wasmmerge
  affects: [ts-bytecode-aot-bundle]

- time: 2026-12-08T09:31:31
  kind: decision
  summary: "用户新实验方向：qzjs 解析 TS → 字节码 → 字节码 AOT wasm + fallthrough 字节码与引擎捆绑；记录可复用件、新建件、硬约束与四个待答问题。"
  source: "imported; original time 2026-11-26 15:33:52; original source: 用户设想 2026-11-26"
  affects: [ts-bytecode-aot-bundle]

- time: 2026-12-08T09:31:32
  kind: decision
  summary: "补充用户核心机制：TS 类型随字节码保留 → 纯路径拆分；快速可行性判断为可行，最小验证用 side table 不做字节码格式改造。"
  source: "imported; original time 2026-11-26 15:40:33; original source: 用户 2026-11-26 补充 + 现有代码事实推断"
  affects: [ts-bytecode-aot-bundle]

- time: 2026-12-08T09:31:32
  kind: note
  summary: "用户澄清：这是思路，先快速判可行性。判断=可行但最小验证用 side table（类型/纯度标注按字节码偏移记录），只翻一个数值循环验证 check 与 p50，再决定是否改字节码格式。"
  source: "imported; original time 2026-11-26 15:40:33; original source: 用户 2026-11-26"
  affects: [ts-bytecode-aot-bundle, aot-roadmap, ast-fragment-split]

- time: 2026-12-08T09:31:32
  kind: decision
  summary: "实验结论：qzjs 字节码拆分可避免证明函数等价，已验证（32 opcode→27 wasm，EQUIVALENCE PASS）；类型驱动边界与更广 opcode 尚未验证。"
  source: "imported; original time 2026-11-26 16:30:39; original source: bench/bytecode-aot 实验：bytecode-split.mjs / dumpbc.c / work.js"
  affects: [ts-bytecode-aot-bundle]

- time: 2026-12-08T09:31:32
  kind: evidence
  summary: "实验 PASS：真实 qzjs 字节码 32 opcode 的循环区间机械翻 wasm（27 映射/5 忽略，mod 展开 4 指令），尾部留 qzjs 解释，7 个 N 全一致。结论：正确性义务降为 opcode 级局部映射，无需函数等价证明；类型驱动边界未验。"
  source: "imported; original time 2026-11-26 16:30:39; original source: bench/bytecode-aot 实验"
  affects: [ts-bytecode-aot-bundle, aot-roadmap, ast-fragment-split]

- time: 2026-12-08T09:31:32
  kind: decision
  summary: "CI 性能结论：字节码拆分 1.03×（65→63ms，N=1e6，7 reps），在噪声内；等价义务降低已证实，性能收益未证实，勿越过证据宣称。"
  source: "imported; original time 2026-11-26 17:29:52; original source: CI run 45790737795 artifact perf-bytecode-split.txt"
  affects: [ts-bytecode-aot-bundle]

- time: 2026-12-08T09:31:32
  kind: evidence
  summary: "run 45790737795 Tier G：interp 65ms vs wasm+bytecode 63ms，1.03×（噪声内），EQUIVALENCE PASS。结论：等价义务降低成立、性能收益未成立。对照 Tier E wasm2c 整 kernel 35.67×，差异在边界交接与 opcode 覆盖。"
  source: "imported; original time 2026-11-26 17:29:52; original source: CI run 45790737795 artifact perf-bytecode-split.txt"
  affects: [ts-bytecode-aot-bundle, aot-roadmap]

- time: 2026-12-08T09:31:32
  kind: reversal
  summary: "推翻 run 45790737795 的 1.03× 结论：那是裸 wasm 走 WAMR Fast Interp 的错误测量。PR #65 用 wamrc AOT（660B .aot）+ {aot} 加载，run 45795490997 实测 71→9ms = 7.89×，EQUIVALENCE PASS。"
  source: "imported; original time 2026-11-26 18:00:04; original source: CI run 45795490997 artifact perf-bytecode-split.txt"
  affects: [ts-bytecode-aot-bundle, aot-roadmap]

- time: 2026-12-08T09:31:32
  kind: decision
  summary: "修正性能结论：此前 1.03× 是裸 wasm 走 WAMR Fast Interp 的测量错误；wamrc AOT 后 run 45795490997 实测 7.89×（71→9ms），EQUIVALENCE PASS。性能收益成立。"
  source: "imported; original time 2026-11-26 18:00:35; original source: PR #65；CI run 45795490997 artifact perf-bytecode-split.txt"
  affects: [ts-bytecode-aot-bundle]

- time: 2026-12-08T09:31:32
  kind: decision
  summary: "ES2023/TS 直接加速验证：6 例中 5 例 PASS（4.63–4.75×），循环内 ??= 显式判不适用；ES2023 语法在纯核之外时 TS 可直接加速。"
  source: "imported; original time 2026-11-26 20:57:08; original source: CI run 45822741871 artifact perf-ts-direct.txt；PR #66/#67"
  affects: [ts-bytecode-aot-bundle]

- time: 2026-12-08T09:31:32
  kind: evidence
  summary: "run 45822741871 Tier H：6 个 TS/ES2023 用例 5 PASS（37–38→8ms，4.63–4.75×）、1 NOT-APPLICABLE（循环内 ??= 引入 is_undefined_or_null）。结论：ES2023 语法在纯核外可直接加速，进循环需扩 opcode 且当前 fail-closed。"
  source: "imported; original time 2026-11-26 20:57:08; original source: CI run 45822741871 artifact perf-ts-direct.txt"
  affects: [ts-bytecode-aot-bundle, aot-roadmap]

- time: 2026-12-08T09:31:32
  kind: note
  summary: "复用既有 AOT 设计的方案（待实现）：① 直接复用 wamrc AOT 部署、build.js glue 的 wasm/.aot 加载与 __call 分派、interp_fn_value/call_value 与新 __wasmCall 桥、qzvm tagged 模型、wasm2c 后端；② 改造复用 verifyPure 判据（移到字节码 side table 的类型/效果标注）、M7 __aot_frag_N 的 f64 ABI（字节码片段同 ABI 注册进 fnMode）、wasm-merge 合并片段进主模块；③ 退役 emitter.js 全函数代码生成与全函数等价证明，47 corpus 改为解释路径 vs 拆分路径的差分判据。集成：split 函数在 meta 仍标 interp，interpJs 纯区间替换为 __wasmCall('frag_N')，片段走 num ABI。"
  source: "imported; original time 2026-11-27 08:40:20; original source: 2026-11-27 设计判定"
  affects: [ts-bytecode-aot-bundle, aot-roadmap, ast-fragment-split]

- time: 2026-12-08T09:31:32
  kind: decision
  summary: "字节码 side table 落地：PR #68 给 quickjs-ng 加 qz_annot 序列化与三个 C API；注入工具往返验证 103B 标注随 523B 字节码完整保留，CI 32 项全绿。"
  source: "imported; original time 2026-11-27 10:22:59; original source: PR #68；bench/bytecode-aot/annotate.c roundtrip"
  affects: [ts-bytecode-aot-bundle]

- time: 2026-12-08T09:31:32
  kind: evidence
  summary: "qzjs 字节码可携带 TS 标注：patch #4 落地，JS_Set/GetFunctionAnnotation + GetFunctionBytecodeValue，annotate.c 往返 OK；下一步 qjsc 自动生成标注并让拆分读字节码标注。"
  source: "imported; original time 2026-11-27 10:22:59; original source: PR #68"
  affects: [ts-bytecode-aot-bundle, aot-roadmap]

- time: 2026-12-08T09:31:32
  kind: note
  summary: "进度（2026-11-27）：PR #68 字节码 side table（patch #4 + 三 C API）已合并；PR #69 串起 TS AST 标注→qjsc 字节码→annotate 注入/读回→拆分 go/no-go，已合并；CI run 45930746850 因 patch #4 在既有 #1–#3 补丁后 dry-run 失败被静默跳过而失败，PR #70 在干净补丁树上重新生成 patch 已合并，复测 run 45933617927 待出结果。本机 5 PASS/1 NOT-APPLICABLE，边界判定已换成字节码标注。polyfill 按用户裁决暂停。"
  source: "imported; original time 2026-11-27 11:22:12; original source: PR #68/#69/#70；CI run 45930746850 / 45933617927"
  affects: [ts-bytecode-aot-bundle, aot-roadmap, polyfill-bundling-policy]

- time: 2026-12-08T09:31:32
  kind: decision
  summary: "更新字节码标注链路的 CI 复测状态：run 45933617927 已成功"
  source: "imported; original time 2026-11-27 11:29:36; original source: GitHub Actions run 45933617927"
  affects: [ts-bytecode-aot-bundle]

- time: 2026-12-08T09:31:32
  kind: evidence
  summary: "CI 复测 run 45933617927 成功，AOT performance matrix 全绿；PR #70 补丁修复已验证。"
  source: "imported; original time 2026-11-27 11:29:36; original source: GitHub Actions run 45933617927"
  affects: [ts-bytecode-aot-bundle, aot-roadmap]

- time: 2026-12-08T09:31:32
  kind: decision
  summary: "记录循环内 ??= 的数值字节码映射与前向分支支持，矩阵提升为 6/6"
  source: "imported; original time 2026-11-27 11:51:58; original source: 2026-11-27 实现与本地 AOT 等价验证"
  affects: [ts-bytecode-aot-bundle]

- time: 2026-12-08T09:31:32
  kind: decision
  summary: "数值 bytecode 片段新增 is_undefined_or_null + 前向分支映射；片段只含 f64，空值检查恒 false，??= 赋值体跳过。保留 PC 解析内部目标，未知/后向/缺失目标 fail-closed。"
  source: "imported; original time 2026-11-27 11:51:58; original source: bench/bytecode-aot/opcode-map.mjs + opcode-map.test.mjs"
  affects: [ts-bytecode-aot-bundle, ast-fragment-split]

- time: 2026-12-08T09:31:32
  kind: evidence
  summary: "本地 wamrc AOT 等价验证：TS/ES2023 6 PASS / 0 NOT-APPLICABLE；原 bytecode split EQUIVALENCE PASS；受控注入单个 FAIL 后 harness exit=1。未测性能。"
  source: "imported; original time 2026-11-27 11:51:58; original source: ts-direct.mjs / bytecode-split.mjs / 受控 QZJS wrapper"
  affects: [ts-bytecode-aot-bundle, aot-roadmap]

- time: 2026-12-08T09:31:32
  kind: decision
  summary: "补充非循环 goto 的 fail-closed 边界"
  source: "imported; original time 2026-11-27 12:26:14; original source: code review + opcode-map.test.mjs"
  affects: [ts-bytecode-aot-bundle]

- time: 2026-12-08T09:31:32
  kind: decision
  summary: "审查发现前向 goto8 会被误映射为循环回边；现只接受 target label 位于 ops[0] 的 goto8，其余显式报错。回归单测覆盖该边界。"
  source: "imported; original time 2026-11-27 12:26:14; original source: BytecodeNullishReview + opcode-map.test.mjs"
  affects: [ts-bytecode-aot-bundle]

- time: 2026-12-08T09:31:32
  kind: evidence
  summary: "审查后回归：opcode mapper 2 PASS；TS/ES2023 AOT 6 PASS / 0 NOT-APPLICABLE；原 bytecode split AOT EQUIVALENCE PASS。"
  source: "imported; original time 2026-11-27 12:26:14; original source: 2026-11-27 本地验证"
  affects: [ts-bytecode-aot-bundle, aot-roadmap]

- time: 2026-12-08T09:31:32
  kind: note
  summary: "循环内 ??= 支持已提交 0f1e83a3、推送并开 PR #71；AOT performance matrix run 45940199611 已触发，待 CI 结果。"
  source: "imported; original time 2026-11-27 12:29:33; original source: PR #71 / GitHub Actions run 45940199611"
  affects: [ts-bytecode-aot-bundle, aot-roadmap]

- time: 2026-12-08T09:31:32
  kind: evidence
  summary: "PR #71 双 CI 全绿：常规 CI run 45940180688 success；AOT performance matrix run 45940199611 success（head 0f1e83a3）。"
  source: "imported; original time 2026-11-27 12:35:55; original source: GitHub Actions runs 45940180688 / 45940199611"
  affects: [ts-bytecode-aot-bundle, aot-roadmap]
