---
id: asan-repro
title: "ASan 套件本地复跑清单"
category: reference
status: active
tags: [asan, testing, memory]
created: "2026-12-22T19:30:46"
updated: "2026-12-23T00:34:51"
---

<!-- compiled_truth -->
# ASan 套件本地复跑清单

CI 的 asan job 已经在跑（默认与 all-features-off 两档）。本地复跑用：

```sh
make verify-asan SIMDE_SRC=/home/gem/project/qzjs/build/_deps/simde-src
```

`SIMDE_SRC` 只在无网络时需要（WAMR 的 FetchContent 要 simde）；有网络可省略。

# 等价的手动命令

```sh
cmake -B build_asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DQZ_BUILD_TESTS=ON \
  -DQZ_WITH_WAMR=ON -DQZ_WITH_TLS=OFF -DQZ_WITH_CRYPTO_EXT=OFF \
  -DQZ_WITH_COMPRESS=OFF -DQZ_WITH_TEXTCODEC=OFF \
  -DCMAKE_C_FLAGS="-fsanitize=address -fno-omit-frame-pointer -g" \
  -DCMAKE_CXX_FLAGS="-fsanitize=address -fno-omit-frame-pointer -g" \
  -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address
cmake --build build_asan --parallel
cd build_asan && ASAN_OPTIONS=detect_leaks=1:detect_stack_use_after_return=0 \
  ctest -E test262 --output-on-failure
```

# 判据与注意

- **必须** `detect_stack_use_after_return=0`：WAMR 的栈边界检测用局部变量地址比对真实栈底，ASan 的假栈在堆上会误报 native stack overflow（见 ci.yml asan job 注释）。
- lean 构建（crypto / compress / textcodec 关闭）下，node-compat 的宿主特性用例由 `QZ_LEAN=1` 条件跳过。
- 预期结果：**44/44**（6 个 qzc AOT 用例因缺 wasm-merge 跳过）。
- 注意：旧的 `make asan` 目标仍传 `QZ_WITH_WAMR=OFF`，在当前「AOT 必须有 wasm 引擎」规则下配置会失败；用 `verify-asan`（WAMR ON）或上面 CI 同款命令。

# Fuzz 冒烟（2026-12-22 实测）

- `make verify-fuzz FUZZ_SECONDS=60`（clang ASan + libFuzzer，`CMAKE_BUILD_PARALLEL_LEVEL=4`）：
  - `Done 54527 runs in 61 second(s)`；整个目标约 **65s**（增量构建已就绪）。
  - corpus：**424 → 1005**（+581 个新输入，位于 `build_fuzz/corpus`，属构建产物，未提交）。
  - 无崩溃、无 ASan 报错。


## Timeline

- time: 2026-12-22T19:30:46
  kind: decision
  summary: "Created this page: ASan 套件本地复跑清单"
  source: created via brain create-page
  affects: [asan-repro]

- time: 2026-12-22T22:54:04
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: make verify-fuzz 2026-12-22
  affects: [asan-repro]

- time: 2026-12-22T23:42:32
  kind: evidence
  summary: "2026-12-22 用新 corpus 重跑 verify-asan：44/44 全绿（build_asan，SIMDE_SRC 离线）。corpus 分类（1005 个输入）：52 个能被 JS_ReadObject 完整反序列化，其余在 read-after-end / checksum / version / symbol type 等处失败；挑 1251 字节的完全解析输入入库为 test/fuzz-corpus/seed-read-ok-60786001.bin，覆盖 atom/字符串/opcode 的完整读取路径（版本绑定 QuickJS BC_VERSION，升级后它退化为普通无效输入，无害）。"
  source: "commit pending; make verify-asan 2026-12-22"
  affects: [asan-repro]

- time: 2026-12-23T00:34:51
  kind: evidence
  summary: "2026-12-23 fuzz 参数实验：-max_len=8192。同一 corpus 快照 A/B 各跑 60s：A（默认）67228 runs、cov 1887、ft 5497、lim 6176；B（-max_len=8192）67843 runs、cov 1880、ft 5491、lim 6188。差异在噪声内，lim 未真正放开（最大 seed 6176），判定无提升，未保留该参数。"
  source: fuzz A/B 2026-12-23
  affects: [asan-repro]
