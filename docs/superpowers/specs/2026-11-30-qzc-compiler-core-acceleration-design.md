# qzc compiler-core acceleration design

日期：2026-11-30

## 目标

用 qzc 编译 qzc 自有的编译器逻辑（driver、emitter、wasm encoder、metadata/loader protocol）为 wasm，再用 `wamrc` 生成 AOT，并让最终 qzc 直接执行这份 AOT，以加速 qzc 自身编译。最终 qzc 不再内嵌或执行旧 `qzc-driver.js`。AOT 只用于 qzc 内部编译器核心；用户产物仍只有 JS+wasm。

验收同时要求：

- 证明编译耗时下降。
- 证明最终 qzc 不依赖 Node，也不依赖 retained JS driver。
- qzc 公共输出仍恰好为 `<base>.js` + `<base>.wasm`。

## 最终裁决（基于现有 AOT 数据与基线）

**加速对象**：`src/qzvm/aot/wasm-encoder.js` 的 `Module.build` 批量字节发射路径，尤其是大 data segment、string/name table 和 ULEB/SLEB 编码。不是 TypeScript parser、AST emitter 遍历、base64 或 mailbox。

依据：

- 1 MiB 字符串 literal 的 `compileTS` 中，`Module.build` 占 78.5–91%，base64 传输接近 0 ms。
- AOT 数值负载比解释器快 9–46×（CI 权威基线 numWork 21.7×），但对象负载 0.11×、字符串 1.08×，tagged wasm 因 `qz.*` 跨界可慢 25–92×。
- zod 热点 78.5% 在不可翻转的 schemas/checks；因此不做“整编译器 AOT 化”。

**方法**：把 encoder 中纯数值/字节循环抽成 qzc 可编译 TS kernel；qzc→wasm，wamrc→AOT；每个 kernel 一次批量调用，绝不逐节点/逐字节跨 `qz.*` 边界。

**停止条件**：若 AOT kernel 的批量调用不能让 1 MiB/17 MiB literal 的端到端 qzc 编译中位数下降 ≥10%，或让小 fixture 回归 >5%，停止并报告。

## 非目标

- 让 TypeScript compiler 本体由 qzc 编译。
- 改变用户产物的 loader/wasm 两文件契约，或给用户产物附加 `.aot`。
- AOT 分发到任意宿主架构；本设计的 qzc 二进制按构建宿主架构生成。
- 在 qzc 运行时调用 Node。
- 保留旧 `qzc-driver.js` 作为必需组件。

## 已验证事实

- `build/qzc-driver.js` 约 10.4 MB；TypeScript compiler 约 9.7 MB（93.8%），qzc-owned emitter/driver 约 0.6 MB。
- `qzc` 只对 `.ts` 走 TS→wasm 管线；`.js` 走旧 bytecode 管线。
- `compileTS` 只收集 `.ts` 源文件。
- `emit/*.js` 使用 CommonJS `require`、TypeScript compiler API、`Buffer` 和 `process`，不能原样交给 qzc。
- 直接把 `typescript.js` 改名为 `.ts` 交给 qzc，39 秒后以 `Maximum call stack size exceeded` 失败。
- 现有 C 宿主通过 `qzc_driver_js` 拼 `initial_script`，再经 `qz_recv_message` 接收 `qzc-chunk/qzc-complete`。

这些事实排除了“编译整个 TypeScript compiler”的路线；本设计只加速 qzc-owned 逻辑。

## 第一性原理与硬门槛

qzc 的产品是供 qzvm 执行的 wasm artifact，不是原生机器码；“把 JS 变成 wasm”本身不等于加速。端到端编译时间由 runtime 启动、TypeScript parse、AST→wasm emit、binary encode、base64/mailbox 传输和文件写入组成。实测：小 fixture 的 `compileTS` 为 46–50 ms，1 MiB 字符串 literal 为 165–214 ms，base64 传输接近 0 ms；时间几乎全在 compiler core。

因此实施必须先做 profile spike：

- 在相同机器、相同输入上分别测 parser、emitter、encoder、mailbox 与 runtime startup。
- 选出 qzc-owned 逻辑中占比最大的可移植热点，作为首批编译为 wasm 的目标。
- 若 AOT 热点在 WAMR 中的执行没有比 QuickJS 中对应 JS 快，或端到端编译中位数没有下降，停止全量移植并报告事实；不得用“已自举”代替“已加速”。

这条门槛优先于“把全部 emitter 移到 wasm”的完整性目标。

## 架构

```text
build stage 0 (bootstrap compiler):
  current qzc (JS driver retained for this stage only)
  + qzc-owned core TS sources
    -> qzc-core.wasm
    -> wamrc -> qzc-core.aot

build stage 1 (final qzc):
  TypeScript parser JS bundle
  + generated qzc-core.wasm + qzc-core.aot
  + qzjs guest wasm
    -> qzc (final C host)

runtime:
  final qzc C host
    -> qzvm realm with TypeScript parser JS and AOT loader glue
    -> qz_host.ts_parse exposes parsed TS IR to qzc-core AOT
    -> qzc-core emits wasm/meta/loader bytes
    -> existing qzc-chunk/qzc-complete mailbox protocol
    -> C host writes exactly two output files
```

最终 binary 中可以保留 TypeScript parser JS，因为它是第三方 parser 数据面；不得保留 `qzc_driver_js` 或 qzc-owned emitter JS 作为执行路径。

## 组件

### 1. TypeScript parser JS bundle

由 `scripts/qzc_ts_bundle.js` 从 `typescript.js` 和最小 Node shim 生成 `qzc-ts-parser.js`。它只负责：

- 提供 `ts` 对象和文件读取 shim。
- 把 `input.ts` 解析为 qzc-core 定义的 versioned IR JSON。
- 暴露 `globalThis.__qzcTsParse(path): string` 给 host bridge。

它不得包含 driver、emitter、wasm encoder、base64 chunk 协议或 loader 模板。

### 2. qzc-owned core TS

新增 `src/qzvm/aot/core/`：

- `protocol.ts`：定义 mailbox envelope、chunk 大小、meta schema。
- `ir.ts`：定义 versioned IR 类型与读取器。
- `emitter.ts`：IR→wasm 指令/函数/表/string table/class/lambda metadata。
- `encoder.ts`：Uint8Array-based wasm binary encoder，替代 `Buffer` 依赖。
- `driver.ts`：argv 解析、调用 parser bridge、调用 emitter、chunk 回传、错误回传。

源码必须能被 qzc 直接编译：只用 `.ts`、ES import、无 `require`、无 Node builtins、无 TypeScript compiler API。

### 3. AOT loader glue

新增小型 `qzc_core_bootstrap.js`，只做：读取临时 `qzc-core.wasm` 与 `qzc-core.aot`，调用 `WebAssembly.instantiate(bytes, { qz_host }, { aot })`，调用导出的 `run()`。它不包含任何 compiler logic，不替代旧 driver。

现有 AOT 路径已使用同一调用形式：`src/qzvm/aot/build.js:107-109`。

### 4. parser bridge

qzjs guest 增加仅 qzc guest 可用的 import：

- `qz_host.ts_parse(path_ptr:i32, path_len:i32, out_ptr:i32, out_cap:i32) -> i32`

外层 JS/PAL 调用 `globalThis.__qzcTsParse(path)` 得到 UTF-8 IR。签名、size probe、失败码与现有 `fs_read_sync` 一致。不得引入 WASI。

### 5. C qzc runtime

`src/qzvm/qzc.c`：

- 删除 `qzc_driver_js` 资源和 JS driver 拼接路径。
- 新增 `qzc_ts_js`、`qzc_core_wasm`、`qzc_guest_wasm` 资源。
- `run_driver` 改用小型 bootstrap script 加载 core wasm，并注入 `__qzcArgv`、`__qzcCwd`、`__qzcTableCap`。
- 保留现有 mailbox 解析、base64 chunk 重组、两文件写入逻辑。
- 临时文件仍用于把内嵌 wasm 暴露给 loader；在失败和成功路径统一清理。

### 6. 构建集成

- `qz_qzc_bootstrap`：用当前可工作的 JS driver 工具链构建，只用于 Stage 0 编译 core TS。
- custom command：`qzc-bootstrap core/driver.ts -o qzc-core` 产出 wasm；`wamrc -o qzc-core.aot qzc-core.wasm` 产出 AOT。
- 最终 `qz_qzc` 资源由 `qzc_ts_js`、`qzc_core_wasm`、`qzc_core_aot`、`qzc_guest_wasm` 生成。
- `QZ_QZC_TS=OFF` 仍走旧 bytecode-only 目标，不依赖 Node/TS/wasm 构建资源。

### 7. 性能证明

新增 `bench/qzc-compiler-core/bench.mjs`：

- fixture：现有小 TS class、zodbench-style 多文件库、17 MiB 大字符串模块。
- 基线：当前 committed qzc（JS driver）。
- 候选：新 qzc（wasm core）。
- 每个 fixture 预热 1 次、计时 5 次，记录中位数 `wall_ms`。
- 通过条件：至少一个 compiler-heavy fixture 中位数下降 ≥10%，且其余 fixture 不回归 >5%。
- 结果写入 JSON，CI 输出对比表。

## 错误与边界

- IR 版本不匹配：core 返回显式 `qzc-error`。
- parser 失败：bridge 返回负码，core 发送 `qzc-error`。
- 输出超过 guest 内存：采用现有 768 KiB chunk 回传，不在内存中累积完整 wasm。
- mailbox 通道死亡：`qz_recv_message(-1)` 已修复为真正无限等待；显式错误帧终止等待。
- 旧 driver 残留：构建资源脚本不再生成 `qzc_driver_js` 符号；契约测试检查其缺失。

## 验收标准

1. 最终 qzc 编译并运行普通 TS、多文件 import、async/generator、tamper-hash 和 17 MiB 大模块 fixture。
2. 最终 qzc 输出恰好 JS+wasm 两文件。
3. guest imports 仅有 `qz_host.*`，包含 `ts_parse`，无 WASI。
4. 最终 qzc binary 无 `qzc_driver_js` 资源，且 e2e 不依赖 retained JS driver。
5. 性能测试满足上述阈值。
6. 完整 CTest 通过。
7. `QZ_QZC_TS=OFF` 构建不依赖 Node/TypeScript/wasm 工具链。

## 风险

- IR 必须覆盖现有 emitter 的全部 AST 形态；缺失会表现为 fixture 编译失败。
- wasm core 可能比 QuickJS 中的 JS emitter 慢，性能门槛未达时不能宣称完成。
- 0.6 MB qzc-owned JS 移植到可编译 TS 是主要工作量；先做 encoder/protocol，再逐步迁移 emitter。
