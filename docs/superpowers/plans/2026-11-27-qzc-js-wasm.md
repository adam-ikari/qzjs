# qzc JS+wasm 实现计划

日期：2026-11-27  
设计：`docs/superpowers/specs/2026-11-27-qzc-toolchain-design.md`

## 目标与边界

- `qzc input.js -o output.bc` 保持原行为。
- `qzc main.ts -o dist/main` 只生成 `dist/main.js` 与 `dist/main.wasm`。
- qzc 是 C 二进制，使用内嵌 qzvm 执行 JS 编译驱动；运行时不需要 Node。
- qzjs guest 无 WASI imports。
- qzc 不生成 AOT、目录包、ELF、C 或 sidecar。

## Task 1：compileTS 内存输出与 noLib

**Files**
- Modify: `src/qzvm/aot/emit/compile-ts.js`
- Test: `src/qzvm/aot/test_qzc_compile.js`

**Change**
1. 先写测试：`outWasm=null` 时不写文件，返回值包含 `wasm` bytes；`compilerOptions.noLib` 可传入。
2. 运行测试观察失败。
3. 让 `compileTS` 合并 `opts.compilerOptions`，仅在有 `outWasm` 时写文件，并返回 `wasm`。
4. 重跑测试与现有 `test_aot.js`。

**Acceptance**
- 新测试通过；旧 Node 调用路径字节输出不变。

## Task 2：qzjs 无 WASI guest 与 interp 桥

**Files**
- Modify: `src/qzvm/guest_entry.c`
- Add: `src/qzvm/guest_qzjs_host.c`
- Modify: `src/qzvm/CMakeLists.txt`
- Test: `test/test_qzc_guest_contract.sh`

**Change**
1. 先写契约测试：构建新 guest，断言无 `wasi_snapshot_preview1`，只允许 `qz_host.*`，并存在 `interp_fn_value`。
2. 新增 `QZ_QZJS_GUEST` 目标 `qzvm-qzjs-guest`，输出 `libqzvm-qzjs.wasm`。
3. 新 guest 用 `qz_host` wrappers 替换 `__wasi_*` imports。
4. guest 增加 `interp_fn_value`，从 `globalThis.__qzc_interp` 取函数并转为 tagged handle。

**Acceptance**
- 契约测试通过；原 `qzvm-guest` 行为不变。

## Task 3：qzc JS 驱动与 loader 模板

**Files**
- Add: `src/qzvm/aot/qzc_driver.js`
- Add: `src/qzvm/aot/qzc_loader.js`
- Add: `scripts/qzc_bundle.js`
- Test: `src/qzvm/aot/test_qzc_driver.js`

**Change**
1. 先写驱动测试：给定 TS 输入，产生 emitter wasm、`qzc.meta` 和含 wasm 文件名占位符的 loader。
2. 驱动调用 `compileTS(..., null, { inModuleLink: true, compilerOptions: { noLib: true } })`。
3. 生成版本化 meta：module/entry/target/imports/strings/fields/classes/functions/lambdas/interp。
4. qzc 编译期把 interp 绑定/片段/入口脚本用 `qz_compile` 生成字节码；loader 从 sibling wasm 读取 `qzc.meta`，实现 qz_host imports、元数据注入、`qz_eval_bytecode`、模块初始化、无参入口和销毁。
5. bundler 将 TypeScript、emitter、driver 与 CommonJS shim 打成一个 qzjs 可执行资源。

**Acceptance**
- 驱动测试通过；loader 不含 `qzvm.js` 或 `qz.*` JS 实现。

## Task 4：C qzc TS 模式

**Files**
- Modify: `src/qzvm/qzc.c`
- Test: `test/test_qzc_ts_e2e.sh`

**Change**
1. 先写 e2e：调用 qzc TS 模式，断言只生成 `.js`/`.wasm`，wasm 含 `qzc.meta`，JS 能定位 sibling wasm。
2. C 入口识别 `.ts`，读取 qzc driver 资源，构造 `globalThis.__qzcArgv`，调用 `qz_create`。
3. 从 mailbox 取 `qzc-result` 或 `qzc-error`。
4. base64 解码 emitter wasm，写临时文件，调用 `wasm-merge` 合并 qzjs guest。
5. 计算合并前 wasm 的 SHA-256，写入 meta.contentHash，追加 `qzc.meta` custom section。
6. 替换 loader 占位符，原子写 `<prefix>.js` 与 `<prefix>.wasm`。
7. 错误返回非零，并清理临时文件。

**Acceptance**
- e2e 生成恰好两文件；缺失 driver/guest/merge 有明确错误；旧 bytecode 测试通过。

## Task 5：CMake 资源与 guest 构建集成

**Files**
- Modify: `CMakeLists.txt`
- Modify: `Makefile`
- Test: clean configure/build

**Change**
1. qzc 构建时用 build-time Node 生成 `qzc-driver.js` 资源；qzc 运行时不调用 Node。
2. 嵌套 wasm toolchain 构建 `qzvm-qzjs-guest`，复制到 qzc 同级。
3. `find_program(WASM_MERGE)`，支持 `WASM_MERGE` cache/env 覆盖。
4. `qzc` 依赖 driver 与 guest 资源；mock 与真 libuv 构建均可用。

**Acceptance**
- 从干净 build 目录构建 qzc，资源齐全，TS e2e 通过。

## Task 6：真实 qzjs 运行验证

**Files**
- Modify: `test/test_qzc_ts_e2e.sh`
- Add fixture: `test/qzc-fixtures/basic.ts`
- Add fixture: `test/qzc-fixtures/interp.ts`

**Change**
1. 基础 TS：数值、字符串、对象、类、闭包、无参 `main`。
2. async/generator：经 meta.interpBc/entryBc 与 guest `qz_eval_bytecode` 真实执行。
3. qzjs 运行 loader，断言输出与退出码。
4. 验证无 WASI imports、无 `qzvm.js`、无额外产物。

**Acceptance**
- qzjs e2e 全部通过。

## Task 7：文档与审查

**Files**
- Modify: `docs/zh/guide/cli.md`
- Modify: `docs/guide/cli.md`
- Modify: `README.md`

**Change**
1. 记录新 TS CLI 与两文件契约。
2. 记录 AOT/wasm2c 是下游工具链。
3. 全分支 diff 审查，运行相关构建、单测和 e2e。
4. 使用选择性 commit；未经用户要求不推送、不 PR、不合并。

**Acceptance**
- 文档与实现一致；所有新增行为有真实测试。

## 进度账本

工作区：`.superpowers/sdd/2026-11-27-qzc-js-wasm/progress.md`

- [x] Task 1
- [x] Task 2
- [x] Task 3
- [x] Task 4
- [x] Task 5
- [x] Task 6
- [x] Task 7
