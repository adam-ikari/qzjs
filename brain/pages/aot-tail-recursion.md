---
id: aot-tail-recursion
title: "AOT 尾递归优化：自尾调用 → wasm loop"
category: decision
status: active
tags: [aot, tco, emitter]
created: "2026-12-29T12:38:23"
updated: "2026-12-29T12:38:23"
---

<!-- compiled_truth -->
## 决策
- AOT emitter 对**顶层函数**的**自尾递归**直接返回做循环化：`return f(args)` / `return cond ? ... : f(args)` → wasm `loop` + 逆序 `local.set` + `br`，不依赖 wasm tail-call 提案，num 与 tagged 两档统一。
- 仅当语义可证等价时启用；其余形态保持普通递归，不改变结果：
  - 普通 Identifier 形参、无默认值/解构/rest、参数数 ≤4、非 void、无 `arguments`、无捕获局部/形参（capNames 空）、非 `__module_init`。
  - 实参个数精确等于形参个数、无 spread、非可选调用；`_tryStack`/`_finallyStack` 非空时逐点回退。
  - 函数名被局部/模块变量遮蔽时回退；每轮循环重置非参数用户局部（num f64 0 / tagged i64 0，匹配 fresh activation）。
  - 实参左到右求值后逆序写回形参槽，避免 `f(b, a)` 旧参数被提前覆盖。
- tagged 使用 `_fnArenaFreeThis` 的函数不在 tail `br` 前回滚 bump：参数可能指向本轮分配，直到最终 return 才按入口槽回收；峰值与普通递归一致。
- 条件表达式尾位置的递归调用也被识别；嵌套 lambda/方法体通过保存并清空 `_tailCtx` 隔离，避免误优化。
- 尚未优化：类方法/闭包/箭头自递归、互递归、void 尾返回、>4 参数、带 try/finally 的尾返回。

## 验证（2026-12-29）
- `node src/qzvm/aot/test_aot.js`（新增 `runTailTco`：num 200k、交换参数、三元 200k、tagged 200k、tagged arena 100k、闭包回退）ALL PASS。
- `node src/qzvm/aot/audit_diff.js test/aot-corpus/audit_corpus53.js` 12/12 match；全部 52 个 corpus 串行 0 diff。
- `node test/m6b-poc/e2e_esemantics.mjs --libqzvm build-inmod/src/qzvm/libqzvm.wasm` 37/37。
- `bash test/test_m6b_e2e.sh build-inmod`、`bash test/test_inmodule_guest_e2e.sh` 全 PASS。


## Timeline

- time: 2026-12-29T12:38:23
  kind: decision
  summary: "Created this page: AOT 尾递归优化：自尾调用 → wasm loop"
  source: implementation 2026-12-29
  affects: [aot-tail-recursion]

- time: 2026-12-29T12:38:23
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: brain update-truth
  affects: [aot-tail-recursion]
