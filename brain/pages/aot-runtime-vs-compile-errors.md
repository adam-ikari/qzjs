---
id: aot-runtime-vs-compile-errors
title: "AOT 错误边界：运行时不确定的错误留到运行时"
category: decision
status: active
tags: [aot, errors, fail-open, policy]
created: "2026-12-15T00:20:44"
updated: "2026-12-15T00:20:44"
---

<!-- compiled_truth -->
AOT 编译期只报静态可判的错误：语法、类型、静态可见的非法构造。

运行时才能确定的事情不在 AOT 期拒绝：某个 host import 是否被调用、某个模块或文件是否存在、某个值是否为函数、动态 require/eval 的代码。生成代码保留这些路径，由运行时在真实上下文里抛错。

实现手段：

- qz_host 的固定导入集全量提供，未使用的能力给“被调用才抛”的桩（例：qzc 编码器内核的 wasm 声明 sqlite_open/call/close，即使 kernel 不使用，也必须能链接）。
- AOT 优先、失败时 fail-open 回退到解释执行，不用编译失败挡住合法程序。
- 编译期报错必须能指向确定的源码位置；拿不到确定结论就不报。

理由：AOT 是优化，不是语义守门员。编译期的假阴性会让合法程序无法运行，而运行时错误带真实的值与调用栈。


## Timeline

- time: 2026-12-15T00:20:44
  kind: decision
  summary: "Created this page: AOT 错误边界：运行时不确定的错误留到运行时"
  source: user directive 2026-12-15
  affects: [aot-runtime-vs-compile-errors]

- time: 2026-12-15T00:20:44
  kind: decision
  summary: Record the user directive
  source: user directive 2026-12-15
  affects: [aot-runtime-vs-compile-errors]

- time: 2026-12-15T00:20:44
  kind: decision
  summary: "User directive: runtime-uncertain errors belong to runtime, not AOT"
  source: user directive 2026-12-15
  affects: [aot-runtime-vs-compile-errors]
