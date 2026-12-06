# qzc encoder AOT acceleration Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 用 qzc 编译 wasm encoder 的批量字节 kernel，经 wamrc AOT 后由 qzc 编译器核心调用，使大输入端到端编译中位数下降 ≥10%。

**Architecture:** 保持 TypeScript parser、AST emitter 与 JS driver 不变；只把 `wasm-encoder.js` 的纯数值/字节循环抽成 qzc 可编译 TS kernel。qzc 生成 kernel wasm，wamrc 生成 AOT，qzc 在构建期嵌入 AOT；运行时按 batch 调用，避免逐节点跨界。

**Tech Stack:** TypeScript、qzc、wamrc/WAMR AOT、QuickJS、C qzc、Node benchmark harness。

**Spec:** `docs/superpowers/specs/2026-11-30-qzc-compiler-core-acceleration-design.md`

## Global Constraints

- 工作区固定 `/home/gem/project/qzjs/.worktrees/qzc-toolchain`。
- 用户产物仍恰好 JS+wasm 两文件，不生成 `.aot`。
- JS driver 暂时保留；本计划不覆盖“移除 JS driver”验收项。
- qzc 运行时不得调用 Node；wamrc/Node 仅构建期使用。
- 新代码注释英文，回答中文。
- brain 读写只通过 `brain` CLI。
- 提交只通过 eval `commit` namespace。
- 每个行为先写测试并观察 RED。
- 性能不达标时停止，不以“已接入 AOT”代替加速。

## Review Focus

- 大 data segment/string table 的字节输出必须逐字节等价；Task 2/4 覆盖。
- AOT kernel 不能逐节点跨界；Task 3 断言 batch call 次数上限。
- 小 fixture 不能回归 >5%；Task 5 覆盖。
- `QZ_QZC_TS=OFF` 不依赖 Node/wamrc；Task 4 覆盖。
- 用户输出不得多出 AOT 文件；Task 5 覆盖。

---

### Task 1: Establish authoritative local baseline

**Files:**
- Create: `bench/qzc-encoder/bench.mjs`
- Test: `bench/qzc-encoder/bench.mjs`

**Interfaces:**
- Produces: JSON with `small`, `literal_1m`, `literal_17m` p50 wall ms for current qzc.

- [ ] **Step 1: Write benchmark harness**

Create harness that generates three fixtures in a temp dir, compiles each with `build-qzc-release/qzc`, warms once, runs 5 times, and writes median wall ms to stdout as JSON. It must also assert output directory has exactly two files.

- [ ] **Step 2: Run baseline**

Run: `node bench/qzc-encoder/bench.mjs --out /tmp/qzc-encoder-baseline.json`
Expected: PASS; JSON exists with all three medians.

- [ ] **Step 3: Commit**

subject `bench(qzc): add encoder acceleration baseline`

### Task 2: Extract byte-equivalent encoder kernels

**Files:**
- Create: `src/qzvm/aot/encoder-kernel/encode.ts`
- Test: `test/test_encoder_kernel_equivalence.js`

**Interfaces:**
- Produces:
  - `uleb(value:number, out:Uint8Array, at:number): number`
  - `sleb(value:number, out:Uint8Array, at:number): number`
  - `emitBytes(out:Uint8Array, at:number, bytes:Uint8Array): number`
  - `f64Bits(value:number): bigint`

- [ ] **Step 1: Write failing equivalence test**

For 1000 deterministic values, compare new kernel outputs against current `wasm-encoder.js` behavior expressed in the test as direct expectations: ULEB bytes for canonical cases (`0`, `127`, `128`, `16383`, `16384`, `0xffffffff`), SLEB for `-1`, `-64`, `-65`, `63`, `64`, and f64 bit patterns for `0`, `-0`, `1.5`, `NaN`. Also verify `emitBytes` copies exactly and returns the new offset.

- [ ] **Step 2: Run test to verify it fails**

Run: `node test/test_encoder_kernel_equivalence.js`
Expected: FAIL because `encode.ts` does not exist.

- [ ] **Step 3: Implement kernels**

Implement pure TS kernels with no Node/TypeScript API and only typed arrays/numbers/bigint.

- [ ] **Step 4: Run equivalence test**

Run: same command.
Expected: PASS.

- [ ] **Step 5: Commit**

subject `feat(qzc): add byte-equivalent encoder kernels`

### Task 3: Compile kernel with qzc and AOT

**Files:**
- Create: `scripts/qzc_encoder_kernel.js`
- Modify: `CMakeLists.txt`
- Test: `test/test_encoder_kernel_aot.sh`

**Interfaces:**
- Consumes: Task 2 kernels.
- Produces: `qzc-encoder-kernel.wasm` + `qzc-encoder-kernel.aot` embedded into qzc as C symbols.

- [ ] **Step 1: Write failing test**

Create shell test that builds `qz_qzc` and asserts generated `qzc_resources.c` contains `qzc_encoder_kernel_wasm` and `qzc_encoder_kernel_aot` symbols with nonzero lengths.

- [ ] **Step 2: Run test to verify it fails**

Run: `bash test/test_encoder_kernel_aot.sh build-qzc-release`
Expected: FAIL with missing symbol.

- [ ] **Step 3: Implement build chain**

`scripts/qzc_encoder_kernel.js` builds a single TS entry from Task 2; CMake custom commands run `qzc-bootstrap` then `wamrc` and extend `qzc_resources.js` inputs. `QZ_QZC_TS=OFF` stays unchanged.

- [ ] **Step 4: Run test to verify it passes**

Run: same command.
Expected: PASS.

- [ ] **Step 5: Commit**

subject `build(qzc): compile encoder kernel to AOT`

### Task 4: Integrate kernel into Module.build

**Files:**
- Modify: `src/qzvm/aot/wasm-encoder.js`
- Test: `test/test_encoder_module_equivalence.js`

**Interfaces:**
- Consumes: AOT kernel batch exports.
- Produces: unchanged `Module.build()` byte output.

- [ ] **Step 1: Write failing equivalence test**

For three generated modules (small, 1MiB data, multi-section), compare `Module.build()` bytes before and after integration by checking SHA-256 against fixtures generated from current implementation.

- [ ] **Step 2: Run test to verify it fails**

Run: `node test/test_encoder_module_equivalence.js`
Expected: FAIL because AOT path is not wired.

- [ ] **Step 3: Wire batch calls**

Replace only bulk byte emission loops in `Module.build` with one AOT call per section/batch. Keep a JS fallback when AOT is unavailable. Assert in test that call count is ≤ number of sections, not per byte.

- [ ] **Step 4: Run test to verify it passes**

Run: same command.
Expected: PASS; hashes equal.

- [ ] **Step 5: Commit**

subject `feat(qzc): use AOT encoder kernel in Module.build`

### Task 5: Speed gate and regression suite

**Files:**
- Modify: `bench/qzc-encoder/bench.mjs`
- Modify: `CHANGELOG.md`

**Interfaces:**
- Consumes: Tasks 1–4.
- Produces: speed decision and documented result.

- [ ] **Step 1: Write failing gate test**

Extend bench with `--baseline` and `--gate` flags. Gate passes only if `literal_1m` and `literal_17m` medians are ≥10% lower than baseline and `small` is not >5% slower.

- [ ] **Step 2: Run gate to verify current failure**

Run: candidate bench then gate command.
Expected: FAIL until integration lands.

- [ ] **Step 3: Run full behavior suite**

Run: `bash test/test_qzc_ts_e2e.sh <abs-build> && bash test/test_qzc_guest_contract.sh <abs-build> && node src/qzvm/aot/test_aot.js`
Expected: PASS.

- [ ] **Step 4: Apply gate**

Run: `node bench/qzc-encoder/bench.mjs --out /tmp/qzc-encoder-candidate.json && node bench/qzc-encoder/bench.mjs --baseline /tmp/qzc-encoder-baseline.json --candidate /tmp/qzc-encoder-candidate.json --gate`
Expected: PASS. If FAIL, stop and report; do not claim acceleration.

- [ ] **Step 5: Commit**

subject `bench(qzc): enforce encoder AOT speed gate`
