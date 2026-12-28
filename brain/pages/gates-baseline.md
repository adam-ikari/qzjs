---
id: gates-baseline
title: "make gates 基线（2026-12-23）"
category: reference
status: active
tags: [gates, static-check, baseline]
created: "2026-12-23T05:52:02"
updated: "2026-12-23T07:16:54"
---

<!-- compiled_truth -->
# make gates 基线

2026-12-23，HEAD `e65849e8`，`make gates` rc=0，五个静态门全部通过：

| 门 | 输出 |
|---|---|
| 文档 C 片段（--ratchet） | `113/113 snippets compile, 0 failed` |
| 站内链接 | `346 in-site links, 0 broken` |
| fuzz 语料对齐 | `fuzz corpus alignment: 4 seeds, 0 drifted` |
| API 声明面 vs 链接面（isolated / thread / mock 三档） | 3 × `OK declaration surface matches link surface` |
| ci.yml YAML | `ci.yml YAML OK` |

无失败、无归因项。

## 耗时

2026-12-23 实测（所有构建产物已就绪）：`make gates` 约 **5s**。

## 与 ci.yml 的一致性

| 门 | ci.yml |
|---|---|
| 文档 C 片段 | ✅ `docs_c_snippet_check.py --ratchet` |
| 站内链接 | ✅ `docs_link_check.py` |
| fuzz 语料对齐 | ✅ `fuzz_corpus_align_check.py build`：CI 带 build 目录，额外校验生成的 seed；本地不带参只查已提交语料 |
| API 声明面 | ✅ 三档：mock（asan job）、isolated + thread |
| ci.yml YAML | ➖ 不补：GitHub 推送时本身会拒绝无效 YAML；本地这条只是 push 前预检 |

CI 还有依赖构建产物的静态检查，不在本地 `make gates` 里：`leaked_get_exception_check.py`、`config_propagation_check.py`（asan job 的构建），`docs_freshness_check.py`、`third_party_notices_check.py`（docs 相关 job）。


## Timeline

- time: 2026-12-23T05:52:02
  kind: decision
  summary: "Created this page: make gates 基线（2026-12-23）"
  source: created via brain create-page
  affects: [gates-baseline]

- time: 2026-12-23T07:16:54
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: "make gates timed 2026-12-23; ci.yml grep"
  affects: [gates-baseline]
