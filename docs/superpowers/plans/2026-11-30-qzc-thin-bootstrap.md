# qzc 薄驱动自举 Implementation Plan

> **SUPERSEDED (2026-11-30):** replaced by the compiler-core acceleration plan.

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 让 qzc1 内嵌并执行 qzc0 生成的薄 TypeScript 驱动 artifact，同时保持 qzc 的 JS+wasm 两文件输出契约。

**Architecture:** Stage 0 用现有 qzc-bootstrap 编译新增薄 driver；Stage 1 生成 loader+driver wasm；Stage 2 的最终 qzc 内嵌该 artifact、retained compiler bundle 和独立 guest wasm。用户产物继续走 C 侧 wasm-merge；嵌套 guest 只负责运行 compiler bundle 并经 mailbox 回传结果。

**Tech Stack:** C、QuickJS、qzvm、WAMR wasm guest、TypeScript/esbuild、Binaryen wasm-merge、CMake、CTest/bash e2e。

**Spec:** `docs/superpowers/specs/2026-11-30-qzc-thin-bootstrap-design.md`

## Global Constraints

- 工作区固定为 `/home/gem/project/qzjs/.worktrees/qzc-toolchain`；主工作树不得改动。
- qzc 最终输出恰好 `<base>.js` + `<base>.wasm`，不生成 sidecar、目录包、AOT、ELF 或 C。
- qzjs guest 只允许 `qz_host.*` imports，不得引入 `wasi_snapshot_preview1`。
- loader 不得内嵌 `qzvm.js`，也不得承担 `qz.*` 动态语义。
- qzc 运行时不得调用 Node；Node/esbuild 仅允许在构建期使用。
- 保留旧字节码模式和现有 `QZ_QZC_TS=OFF` bytecode-only 构建。
- 代码注释使用英文；回答和提问使用中文。
- brain 读写只通过 `brain` CLI。
- 提交只通过 eval `commit` namespace；禁止 `git add`/`git commit`。
- 每个新行为先写行为测试并观察 RED，再写实现。
- 不推送、不 PR、不合并。

## Review Focus

- 普通用户 loader 没有 `__qzcBootstrap`：必须保持 sibling wasm 加载和入口调用；由 Task 3 的 `test_qzc_ts_e2e.sh` 覆盖。
- 嵌套 guest 被加入新 import 后仍不得出现 WASI：由 Task 2 的 `test_qzc_guest_contract.sh` 覆盖。
- 10.9 MB compiler bundle 与 17 MiB 大模块输出不能让嵌套 guest OOM：由 Task 6 的大模块 e2e 覆盖。
- guest trap、driver 异常或子进程崩溃不能让 C 宿主永久等待：由 Task 6 的错误 fixture 覆盖。
- 最终 qzc 必须仍只生成 JS+wasm 两文件：由 Task 5 的 `test_qzc_bootstrap_e2e.sh` 覆盖。

---

## File Structure

- `src/host/qzjs.c`：修复 `qz_recv_message` 无限等待语义。
- `test/host_contract_e2e.c`：新增无限等待回归。
- `src/qzvm/guest_entry.c`：新增 `qz_host.fs_read_sync/post_message` imports 与 guest JS helpers。
- `test/test_qzc_guest_contract.sh`：扩展 import 契约。
- `src/qzvm/aot/qzc_loader_source.js`：qzc-only 桥接与 bootstrap 注入，全部由 `__qzcBootstrap` 门控。
- `src/qzvm/aot/qzc_driver.js`：暴露稳定的 `__qzcBuildQzc` 函数；保留旧自动执行路径。
- `src/qzvm/aot/qzc_bootstrap.ts`：薄 TS driver entry。
- `scripts/qzc_resources.js`：生成 loader JS、driver wasm、compiler JS、guest wasm 四组 C 资源。
- `src/qzvm/qzc.c`：Stage 2 运行时注入 bootstrap、临时文件与错误清理。
- `CMakeLists.txt`：拆分 qzc-bootstrap 与最终 qzc，加入 Stage 1 custom command。
- `test/test_qzc_bootstrap_e2e.sh`：薄自举两阶段行为、错误路径与两文件输出。

### Task 1: Fix infinite mailbox wait

**Files:**
- Modify: `src/host/qzjs.c:338-393`
- Test: `test/host_contract_e2e.c`

**Interfaces:**
- Consumes: `qz_recv_message(qz_t *rt, char **json, size_t *len, int timeout_ms)`；`timeout_ms == -1` 文档语义为无限等待。
- Produces: `timeout_ms == -1` 不再退化为 1ms；后续 task 可安全阻塞等待 driver 结果。

- [ ] **Step 1: Write the failing test**

在 `test/host_contract_e2e.c` 增加线程函数 `post_infinite_wait_later(void *arg)`：睡眠 200ms 后对传入 `qz_t *` 调用 `qz_post_message`，message 为 `{"n":99}`。在 `main` 新增“路径 4”：创建 realm，`initial_script` 为空，启动线程，调用 `qz_recv_message(rt, &json, &len, -1)`；断言返回 0 且 JSON 含 `"n":99`，然后 `pthread_join`。

- [ ] **Step 2: Run test to verify it fails**

Run: `cmake --build build-qzc-release --target host_contract_e2e && ./build-qzc-release/host_contract_e2e ./build-qzc-release/qzjs`
Expected: FAIL；`qz_recv_message(-1)` 在 1ms 内返回 1，未收到消息。

- [ ] **Step 3: Implement the fix**

`src/qzjs.c` 只把 `wait == 0` 刷新为 1ms；`wait == -1` 传给 `poll` 时保持 -1，并保留线程占用保护。

- [ ] **Step 4: Run test to verify it passes**

Run: 同 Step 2。
Expected: PASS；输出无 `FAIL`。

- [ ] **Step 5: Commit**

用 eval `commit.draft()` 提交本 task，subject `fix(host): keep infinite mailbox wait blocking`。

### Task 2: Add no-WASI guest bridge imports

**Files:**
- Modify: `src/qzvm/guest_entry.c`
- Modify: `src/qzvm/aot/qzc_driver.js`
- Test: `test/test_qzc_guest_contract.sh`

**Interfaces:**
- Consumes: `qz_host` import ABI：`ptr+len` linear memory 参数。
- Produces:
  - `qz_host.fs_read_sync(path_ptr:i32, path_len:i32, out_ptr:i32, out_cap:i32) -> i32`
  - `qz_host.post_message(json_ptr:i32, json_len:i32) -> i32`
  - guest globals `__qzcReadFileSync(path: string): string` 和 `__qzcPostMessage(jsonText: string): void`
  - 生成应用 `qzc.meta.imports` 包含 `fs_read_sync`、`post_message`

- [ ] **Step 1: Write the failing test**

`test/test_qzc_guest_contract.sh` 的 import 名单增加 `fs_read_sync`、`post_message`。在 `test/test_qzc_ts_e2e.sh` 的 meta Node 断言中，读取 custom section JSON 后断言 `meta.imports` 含这两个名字。

- [ ] **Step 2: Run tests to verify they fail**

Run: `bash test/test_qzc_guest_contract.sh build-qzc-release && bash test/test_qzc_ts_e2e.sh build-qzc-release`
Expected: FAIL with `missing qz_host.fs_read_sync`；guest contract 先失败。

- [ ] **Step 3: Implement imports and helpers**

`guest_entry.c` 用 `__attribute__((import_module("qz_host"), import_name(...)))` 声明两个函数；`__qzcReadFileSync` 先 size probe 再读取；`__qzcPostMessage` 接受 JSON 文本并传到 `qz_host.post_message`。`qzc_driver.js` 的 `imports` 数组增加两项。保持所有新代码英文注释。

- [ ] **Step 4: Run tests to verify they pass**

Run: 同 Step 2。
Expected: PASS；两个脚本末尾分别输出 guest contract 与 loader 两文件 PASS。

- [ ] **Step 5: Commit**

subject `feat(qzc): add synchronous FS and mailbox guest bridge`。

### Task 3: Gate loader qzc-only behavior

**Files:**
- Modify: `src/qzvm/aot/qzc_loader_source.js`
- Test: `test/test_qzc_ts_e2e.sh`

**Interfaces:**
- Consumes: Task 2 的 `qz_host.fs_read_sync/post_message`。
- Produces: `globalThis.__qzcBootstrap` 存在时注入 bootstrap、允许 `__QZC_WASM_NAME__` 覆盖并上报 `qzc-error`；不存在时普通 loader 路径完全不变。

- [ ] **Step 1: Write the failing test**

创建 `test/test_qzc_loader_gating.js`：用真实 loader source 字符串构造可执行函数，替换 `__QZC_WASM_NAME__` 占位符，并用 stub `WebAssembly.instantiate` 捕获 `qz_host` imports、stub guest exports（`memory/alloc/qz_create/qz_eval/qz_destroy`）返回最小 fake realm。做两次执行：
- 无 `__qzcBootstrap` 时，断言 imports 只有原有 7 项，且没有调用外层 `postMessage`；
- 有 `__qzcBootstrap` 时，断言 imports 含 `fs_read_sync/post_message`，注入调用收到 bootstrap JSON，并且外层 `postMessage` 被调用一次。

- [ ] **Step 2: Run test to verify it fails**

Run: `node test/test_qzc_loader_gating.js`
Expected: FAIL；当前 loader 没有 gated imports/注入路径。

- [ ] **Step 3: Implement gated loader behavior**

在 loader IIFE 中计算 `const bootstrap = globalThis.__qzcBootstrap`。仅当 `bootstrap` 存在时：
- `qzHost.fs_read_sync` 调外层 `globalThis.__native__.fsReadSync` 并写 guest memory；
- `qzHost.post_message` 解码 JSON 并调外层 `globalThis.postMessage`；
- wasm 文件名用 `globalThis.__QZC_WASM_NAME__ || __QZC_WASM_NAME__`；
- 注入 `__qzcBootstrap`/`__qzcCwd`；
- catch 发送 `qzc-error`。
非 bootstrap 分支保持原代码路径。

- [ ] **Step 4: Run tests to verify they pass**

Run: `node test/test_qzc_loader_gating.js && bash test/test_qzc_ts_e2e.sh build-qzc-release`
Expected: PASS；gating 测试两种模式均通过，普通 TS e2e 无 `qzc-error`。

- [ ] **Step 5: Commit**

subject `feat(qzc): gate bootstrap-only loader bridge`。

### Task 4: Build thin driver entry and four-resource generator

**Files:**
- Modify: `src/qzvm/aot/qzc_driver.js`
- Create: `src/qzvm/aot/qzc_bootstrap.ts`
- Modify: `scripts/qzc_resources.js`
- Test: `test/test_qzc_resources_contract.js`

**Interfaces:**
- Consumes: Task 2/3 的 guest helpers 和 gated loader。
- Produces:
  - `globalThis.__qzcBuildQzc(input, wasmName, moduleName, moduleVersion) -> {wasm, meta, loader}`
  - `qzc_bootstrap.ts` 从 `__qzcBootstrap.compilerPath` 读取 compiler bundle 并调用 `__qzcBuildQzc`
  - generated C symbols `qzc_driver_js`、`qzc_driver_wasm`、`qzc_compiler_js`、`qzc_guest_wasm` 及同名 `_len`

- [ ] **Step 1: Write the failing test**

创建 `test/test_qzc_resources_contract.js`：先构造两个最小临时输入文件（文本 JS 和 fake wasm bytes），运行 `node scripts/qzc_resources.js <js> <wasm> <compilerJs> <guestWasm> <out.c>`，读取输出 C 文本，断言四个数组和四个长度符号均出现，且 fake wasm 的字节数对应 `_len`。

- [ ] **Step 2: Run test to verify it fails**

Run: `node test/test_qzc_resources_contract.js`
Expected: FAIL；当前脚本只接受 3 个参数且不生成 driver wasm/compiler JS 符号。

- [ ] **Step 3: Implement driver export, bootstrap TS and resource generator**

- `qzc_driver.js` 末尾增加 `globalThis.__qzcBuildQzc = buildQzc;`，保留 `module.exports` 与自动执行块。
- 新建 `qzc_bootstrap.ts`：用 `globalThis.__qzcBootstrap` 注入 `process/Buffer/__dirname/__filename` 与最小 UTF-8 helpers，调用 guest helper 读 compiler bundle，`eval` 后调用 `__qzcBuildQzc`，按 chunk 协议回传，catch 回传 `qzc-error`。
- `scripts/qzc_resources.js` 接受四个输入并生成四组 C 数组/长度。

- [ ] **Step 4: Run test to verify it passes**

Run: `node test/test_qzc_resources_contract.js`
Expected: PASS。

- [ ] **Step 5: Commit**

subject `feat(qzc): add thin bootstrap source and four-resource generator`。

### Task 5: Split build stages and wire final qzc runtime

**Files:**
- Modify: `CMakeLists.txt`
- Modify: `src/qzvm/qzc.c`
- Test: `test/test_qzc_bootstrap_e2e.sh`

**Interfaces:**
- Consumes: Task 4 的四组资源符号；Task 1 的无限等待修复。
- Produces: host 可执行 `qzc-bootstrap`（Stage 0）与最终 `qzc`（Stage 2）。

- [ ] **Step 1: Write the failing test**

创建 `test/test_qzc_bootstrap_e2e.sh`：
- 编译 fixture TS，调用 `qzc-bootstrap <fixture>.ts -o <work>/stage1`，断言恰好生成 `stage1.js` + `stage1.wasm` 两个文件；
- 调用最终 `qzc <fixture>.ts -o <work>/final`，断言恰好两个文件；
- 在 final 输出目录运行 `qzjs final.js`，断言 stdout 为 `42`；
- 断言 Stage 1 生成的 `stage1.js` 不含 `__qzcArgv` 自动执行标识，且包含 sibling wasm 文件名；
- 断言 final 输出目录只有 JS+wasm 两个文件。

- [ ] **Step 2: Run test to verify it fails**

Run: `bash test/test_qzc_bootstrap_e2e.sh build-qzc-release`
Expected: FAIL；`qzc-bootstrap` 尚未构建。

- [ ] **Step 3: Implement CMake stages**

- 把现有 `qz_qzc` C 目标复制为 `qz_qzc_bootstrap`，输出 `qzc-bootstrap`，继续使用当前两资源生成脚本。
- 新增 custom command 运行 `qzc-bootstrap src/qzvm/aot/qzc_bootstrap.ts -o ${CMAKE_CURRENT_BINARY_DIR}/qzc-driver`。
- 最终 `qz_qzc` 使用 Task 4 的四资源输出。
- `QZ_QZC_TS=OFF` 仍生成空 stub。

- [ ] **Step 4: Implement final qzc bootstrap runtime**

`qzc.c` 的 Stage 2 `run_driver` 使用生成的 loader JS 作为 `initial_script`；写临时 `qzc-compiler-*.js` 和 `qzc-driver-*.wasm`；注入 `__qzcBootstrap={argv,cwd,tableCap,compilerPath}` 与 `__QZC_WASM_NAME__`；沿用现有 chunk 解析；所有失败与完成路径删除临时文件。

- [ ] **Step 5: Run test to verify it passes**

Run: `cmake --build build-qzc-release --target qz_qzc --parallel 4 && bash test/test_qzc_bootstrap_e2e.sh build-qzc-release`
Expected: PASS；两阶段都输出两文件，final fixture 输出 `42`。

- [ ] **Step 6: Commit**

subject `feat(qzc): build final compiler with generated driver artifact`。

### Task 6: Verify nested-guest globals, memory and error paths

**Files:**
- Modify: `test/test_qzc_bootstrap_e2e.sh`
- Test: `test/test_qzc_ts_e2e.sh`

**Interfaces:**
- Consumes: Task 5 的最终 qzc。
- Produces: globals、17 MiB、错误回传三项验收证据。

- [ ] **Step 1: Write the failing tests**

在 bootstrap e2e 增加：
- `error.ts`：`throw new Error("driver-error")` 的顶层或入口异常，断言 qzc 返回非零且 stderr 含 `driver-error`；
- `globals.ts`：使用 `TextEncoder`、类与 generator 的 fixture，断言运行结果正确；
- 17 MiB fixture 已在 `test_qzc_ts_e2e.sh`，复用它，不新增重复大文件。

- [ ] **Step 2: Run tests to verify they fail**

Run: `bash test/test_qzc_bootstrap_e2e.sh build-qzc-release && bash test/test_qzc_ts_e2e.sh build-qzc-release`
Expected: 新增 error/globals 断言先 FAIL；大模块 fixture 若 nested guest OOM 也 FAIL。

- [ ] **Step 3: Implement minimal fixes only if tests expose gaps**

- globals 缺失：在 `qzc_bootstrap.ts` 增加对应 shim，不扩大 guest API。
- 内存不足：把 compiler bundle 注入改为分段读取；不得扩大 initial script。
- 错误未回传：在 gated loader catch 和 driver catch 中统一发送 `qzc-error`，并保证 C 收到后清理临时文件。

- [ ] **Step 4: Run full qzc behavior suite**

Run: `bash test/test_qzc_bootstrap_e2e.sh build-qzc-release && bash test/test_qzc_ts_e2e.sh build-qzc-release && bash test/test_qzc_guest_contract.sh build-qzc-release`
Expected: 三个脚本全 PASS。

- [ ] **Step 5: Commit**

subject `test(qzc): pin nested guest globals, memory and error paths`。

### Task 7: Final build, docs and regression gate

**Files:**
- Modify: `CHANGELOG.md`
- Modify: `README.md` 或 qzc CLI 文档（仅必要说明）
- Test: full CTest

**Interfaces:**
- Consumes: Tasks 1–6 的全部行为。
- Produces: 可交付分支与文档更新。

- [ ] **Step 1: Write the failing documentation check**

在 `test/test_qzc_bootstrap_e2e.sh` 增加断言：`qzc --help` 输出包含 TypeScript 用法；README/CHANGELOG 中不含“qzc 生成 AOT/C/sidecar”的错误承诺。

- [ ] **Step 2: Run the check to verify it fails**

Run: `bash test/test_qzc_bootstrap_e2e.sh build-qzc-release`
Expected: FAIL with missing help/doc assertion。

- [ ] **Step 3: Update docs and changelog**

记录薄自举不改变两文件输出、不调用 Node at runtime、AOT/C 仍属其他工具链。

- [ ] **Step 4: Run full verification**

Run: `cmake --build build-qzc-release --parallel 4 && ctest --test-dir build-qzc-release --output-on-failure`
Expected: 构建和 CTest 全 PASS；若既有失败按名称记录，不得静默忽略。

- [ ] **Step 5: Commit**

subject `docs(qzc): document thin bootstrap and final contracts`。

## Self-Review

- Spec coverage: 两阶段 artifact、no-WASI bridge、gated loader、保留 merge、无限等待修复、错误/内存/smoke、两文件输出、QZ_QZC_TS=OFF 均有 task。
- Type consistency: `qzc_driver_wasm`、`qzc_compiler_js`、`qzc_bootstrap.ts`、`__qzcBuildQzc`、`fs_read_sync/post_message` 名称在 Task 2–5 一致。
- Review Focus: 五项均映射到 Task 2/3/5/6 的可执行测试。
- Proportion: 计划主要锁定文件、签名命令和断言，未逐行实现代码。
