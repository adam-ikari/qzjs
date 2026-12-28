---
id: aot-perf-memory-baseline
title: "AOT 性能与内存基线（CI 权威）"
category: reference
status: active
tags: [aot, performance, memory, baseline, ci]
created: "2026-11-23T17:32:36"
updated: "2026-12-28T14:50:22"
---

<!-- compiled_truth -->
## 结论

唯一权威基线来自 CI job `aot-perf-baseline`（ubuntu-latest，Release qzjs，Node 22.23.5，wamrc 2.4.5，zod 4.6.5）。本地测量只用于开发验证，不写回基线。基线文件 `test/perf_baselines/aot.json`，采集脚本 `bench/aot-product/baseline_ci.mjs`。

## 首次基线（commit 23d621f5，CI run 45139911795）

- 构建：aotp 920 ms、mix 1230 ms、str 738 ms、zodbench AOT 60.5 s / interp 4.8 s。
- 产物：zodbench wasm 4.77 MB、aot 6.57 MB、glue 1.80 MB、interpJs 0.83 MB。
- p50（AOT / interp / speedup）：computeWork 2.22/10.40 ms 4.68×；jsonWork 652/38.1 ms 0.058×；validationWork 3627/44.6 ms 0.012×。
- 微基准：numWork 238/5155 ms 21.7×；objWork 37.2/4.11 ms 0.11×；strWork 15.3/16.5 ms 1.08×。
- zodbench bench(100)：114.2/0.508 ms 0.004×。AOT 当前瓶颈是 tagged/宿主跨界，纯数值快路径保留 4.7–21.7×。
- 峰值 RSS：空 qzjs 8.6 MiB；产品 AOT 18.2–59.2 MiB；zodbench AOT 62.6 MiB、interp 21.5 MiB。

## 2026-12-10 AOT performance matrix（当前，master `d6df3498`，run 48344978439）

环境：ubuntu-latest / AMD EPYC 7763 4 vCPU / WAMR + wamrc 2.4.5 / 5 reps p50。
`qzc-wasm-AOT` 对 `qzjs-interp` 的 p50 毫秒（比值 >1 = AOT 快）：

| 负载 (N) | qzjs-interp | qzc-wasm-AOT | 比值 |
|---|---:|---:|---:|
| computeWork (200000) | 20.06 | 2.5 | 8.02× |
| jsonWork (50000) | 100.686 | 0.14 | 719.19× |
| validationWork (20000) | 6.687 | 0.06 | 111.45× |
| mixedWork (200000) | 19.927 | 2.5 | 7.97× |
| hpackIntBatch (200000) | 42.556 | 0.55 | 77.37× |
| varintBatch (200000) | 49.653 | 2.261 | 19.86× |
| hashBatch (200000) | 12.312 | 2.5 | 4.92× |
| policyGate (20000) | 3.146 | 0.06 | 52.43× |

8 个负载全部 ≥1，满足「AOT/wasm 不得慢于 qzjs interp」的约束。早期
jsonWork 0.05×、validationWork 0.01× 的结论已被后续优化取代。

注意：`aot-perf-baseline` job 目前产出为空（zodbench 的 wamrc 编译失败，
2026-12-08 run 48092717740 实测），当前可用数字来自上面的矩阵档。

## 复用

CI 每次发布 artifact；后续 PR 调用 `test/compare_perf.py --baseline test/perf_baselines/aot.json --out /tmp/aot-baseline.out --section aot` 只报 Δ%，不设硬门槛。换 runner/工具链必须重建基线。


## Timeline

- time: 2026-11-23T17:32:36
  kind: decision
  summary: "Created this page: AOT 性能与内存基线（CI 权威）"
  source: CI run 45139911795
  affects: [aot-perf-memory-baseline]

- time: 2026-11-23T17:32:36
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: CI run 45139911795
  affects: [aot-perf-memory-baseline]

- time: 2026-11-23T17:32:36
  kind: evidence
  summary: "首次 CI 基线：commit 23d621f5，run 45139911795；纯数值 AOT 4.7–21.7×，tagged 路径 0.01–0.11×；峰值 RSS zodbench AOT 62.6 MiB/interp 21.5 MiB。"
  source: CI artifact aot-perf-baseline-23d621f539cfc34bbb91bb2070197d7cd2db5c4d
  affects: [aot-perf-memory-baseline]

- time: 2026-12-10T00:20:44
  kind: decision
  summary: "AOT 性能矩阵 2026-12-10：8 个负载 qzc-wasm-AOT 全部快于 qzjs-interp（4.92×–719×）"
  source: "run 48344978439（master d6df3498）"
  affects: [aot-perf-memory-baseline]

- time: 2026-12-28T11:23:40
  kind: decision
  summary: "CI ci.yml 新增 aot-cross-runtime job（record-only，artifact aot-cross-runtime-json）：同一 bench/aot-product 8 负载覆盖 qzjs-interp / qzc-wasm-AOT / node / bun / bun-compile / quickjs；aot-perf.yml Tier A 同步加入 bun/bun-compile 与 JSON 输出。本地用 run_wamr.js --json 验证通过，权威数值待 CI run。"
  source: ci aot-cross-runtime integration
  affects: [aot-perf-memory-baseline, runtime-perf-baseline]

- time: 2026-12-28T11:45:20
  kind: evidence
  summary: "CI run 52218420824（PR merge 1e7032416c）新 job aot-cross-runtime 成功，artifact aot-cross-runtime-json 首组数据：qzc-wasm-AOT vs qzjs-interp p50 computeWork 10.475→3ms (3.49×), mixed 10.327→3ms (3.44×), hpack 19.681→4ms (4.92×), varint 24.022→5ms (4.80×), hash 5.569→3ms (1.86×), json/validation/policy 达 Date.now 毫秒分辨率下限（<0.1ms）；Node/Bun 在 compute/mixed/hpack/varint/hash 多数仍快于 AOT，validation/policy 由 AOT 领先。Tier RSS(MiB): qzjs-interp 8.6, qzc-AOT 37.9, node 51.8, bun 40.7, bun-compile 40.1, quickjs 8.7。构建 compile 430ms / merge 138ms / wamrc 21674ms，合并 wasm 1.46MB / aot 2.46MB。"
  source: "CI run 52218420824, artifact aot-cross-runtime-json"
  affects: [aot-perf-memory-baseline, runtime-perf-baseline]

- time: 2026-12-28T14:50:22
  kind: evidence
  summary: "2026-12-28 AOT num 快路径 codegen 优化（PR #105，merge 7fc6a466，CI run 52241536526，artifact aot-cross-runtime-json）：num 条件直发 i32 + 位运算 ToInt32 快路径/字面量折叠，AOT p50 相对 master f878ca2d 旧 artifact：computeWork 4->3ms、mixedWork 3->2ms、hpackIntBatch 4->0.6ms、varintBatch 6->2ms、hashBatch 4->2ms；tsc-wasm-AOT 更细粒度 p50：compute 3.765->2.855、mixed 4.257->2.598、hpack 3.865->0.540、varint 5.515->2.375、hash 3.716->2.145。CI 34/34 job 全通过（run 52241536526）。"
  source: "CI run 52241536526 artifact aot-cross-runtime-json; master merge 7fc6a466"
  affects: [aot-perf-memory-baseline, aot-performance-model]
