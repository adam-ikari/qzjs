# qzc 工具链设计

状态：提案，待用户批准。  
日期：2026-11-27  
工作树：`feat/qzc-toolchain`，基于 `origin/master@c4ddb1727482a4d6934f4da20a9338cd2e9b6757`。

## 意图

把 `qzc` 从“JS → QuickJS 字节码”的单点工具扩展为唯一 TS 工具链入口。它接收 TypeScript，生成两类产物：

1. **跨平台分发产物**：内嵌 qzvm 的独立 wasm 模块。
2. **绑定运行机器的产物**：qzjs AOT 目录包，或原生可执行程序。

`qzc` 是构建工具箱，不负责探测、准备或保证使用者的运行时环境。产物必须明确声明 imports、目标架构、ABI 和入口契约；运行环境由使用者提供。

## 目标

- 保留现有 `qzc input.js -o output.bc` 行为。
- TS 解析、emitter、qzvm 合并、元数据嵌入、AOT 和打包统一由 `qzc` 入口驱动。
- 独立 wasm 单文件内嵌应用代码、qzvm 和运行元数据。
- qzjs 包使用 JS + wasm，但 JS 仅是薄 loader，不包含 `qzvm.js` 或动态语义 shim。
- qzjs 包在构建期完成 AOT；运行期 AOT 优先，失败时回退到包内 wasm。
- 原生 ELF 只内嵌 AOT + WAMR runtime + 最小宿主，不携带 wasm 解释执行回退。
- qzc 与 qzjs 共用 qzvm 源码、WAMR 版本/配置、元数据格式、生命周期 ABI 和宿主 import 契约。
- 每个新行为都有真实行为测试；性能数字只来自带 run ID 的 CI。

## 非目标

- 不把独立 `.aot` 作为 qzc 公开产物。AOT 只是构建期中间结果，只能内嵌到绑定机器的包或 ELF。
- 不保证任意 wasm 引擎、qzjs、OS 或 CPU 都能运行产物。
- 不在运行时由 qzjs 编译 TS、合并模块或生成 AOT。
- 不生成 `.meta.json`、`.strings.json`、`.interp.js` 等运行必需 sidecar。
- 不在最终产物中使用 `qzvm.js` 作为 `qz.*` 实现。
- 不把多模块 emitter + qzvm 作为最终形态。
- 不生成 ELF + wasm + WAMR 解释器组合。
- 首版不实现 wasm2c、独立 `.so` 或 bare-metal；wasm2c 保留为后续同层原生后端。
- 不改 qzjs 的公开 JS API 承诺，也不把 qzjs 当业务应用运行时。

## 约束

- qzjs 是引擎，不是 app；产物统一称 module/program package，文件名按输入模块名生成。
- qzjs 专用 wasm/AOT 不得导入 `wasi_snapshot_preview1`，只使用 `qz_host.*` 或零平台 imports。
- 面向纯 wasm 引擎的独立 wasm 使用 WASI guest 变体，导入所需 WASI 子集和 `qz_host.*`。
- 独立 wasm 的完整外部依赖边界就是 wasm imports。
- qzc 不自动探测本机 qzjs/WASI；guest 变体由显式目标选择。
- AOT 不会消除 imports，只改变代码表示。
- 旧主工作树有大量未提交改动，本设计及后续实现必须留在独立 worktree。
- 提交使用选择性 commit，不触碰主工作树或其他代理的改动。

## 方案

### 候选

1. **qzc 包装现有 `build.js`**：改动最小，但保留第二套用户 CLI、元数据 sidecar 和 JS shim，无法形成统一契约。否决。
2. **qzc 作为唯一入口，内部复用 `compileTS`**：前端与合并逻辑复用，qzc 统一产物、诊断和打包。选定。
3. **用 C 重写 emitter**：重复实现 tsc AST、类型分析和现有 wasm 发射器，维护成本高。否决。

### 原生后端

- **WAMR AOT**：首版选定。复用现有 `wamrc`、WAMR runtime、交叉编译参数和 qzjs AOT 加载路径。
- **wasm2c**：保留为后续替代后端，从同一合并 wasm 分叉；不复用 WAMR AOT/runtime。

## 架构

```mermaid
flowchart LR
    TS[TypeScript] --> QZC[qzc]
    QZC --> EM[emitter wasm]
    QZVM[libqzvm guest] --> MERGE[merged wasm + qzc.meta]
    EM --> MERGE
    MERGE --> WASM[standalone .wasm]
    MERGE --> AOT[wamrc AOT]
    AOT --> PKG[qzjs directory package]
    WASM --> PKG
    AOT --> ELF[WAMR ELF]
```

构建期与运行期分离：

```text
构建期 qzc：
TS → emitter wasm → 合并 qzvm → 元数据 → AOT → 包/ELF

运行期 qzjs：
loader.js → WAMR → AOT（失败回退 wasm）→ 内嵌 qzvm
```

## qzc 内部职责

`qzc` 是唯一用户入口，内部阶段如下：

`qzc` 本体保持 C 二进制，内嵌 qzvm 并创建 JS realm，qzvm 内运行 JS 编译驱动、`compileTS` 和 emitter；TS 管线不依赖 Node。`wasm-merge`、`wamrc` 和 ELF 所需 C 编译器仍作为外部原生工具调用。

1. 解析 CLI，选择产物类别和 guest 变体。
2. 调用 `compileTS`，在临时目录生成 emitter wasm 与元数据。
3. 用 `wasm-merge` 合并 emitter wasm 与选定的 `libqzvm` guest。
4. 嵌入版本化 `qzc.meta`，生成模块身份、target、import 清单和内容哈希。
5. 按输出类别生成：
   - 独立 wasm；
   - qzjs 目录包；
   - WAMR ELF。
6. 校验产物结构、imports、exports、元数据和哈希。
7. 清理临时文件，返回明确退出码。

`emitter.js` / `compileTS` 是内部编译库，不再是用户工具入口。现有 `build.js` 在 bench、测试和文档迁移到 qzc 后删除。

## CLI 提案

```bash
# 旧模式保持不变
qzc input.js -o output.bc

# 跨平台分发产物
qzc main.ts --output wasm -o main.wasm

# 绑定 qzjs 运行机器的目录包
qzc main.ts --output package --runtime qzjs -o dist/main.qza

# 绑定本机架构的原生可执行程序
qzc main.ts --output executable -o dist/main
```

公共选项：

- `--module-name <name>`：默认取入口源文件 basename。
- `--module-version <version>`：可选，不把版本编码进 wasm 语义。
- `--entry <name>`：默认 `main`；未指定入口时只执行模块初始化。
- `--target-arch <arch>` / `--target-abi <abi>`：透传给 `wamrc`，仅用于绑定机器产物。
- `--debug`：保留调试信息，不改变运行语义。

不提供 `--output aot`。

## 模块命名

模块身份与物理文件名分离：

| 概念 | 作用 | 示例 |
|---|---|---|
| module name | 逻辑身份、诊断、入口命名 | `main` |
| module version | 发布版本，可选 | `1.2.0` |
| content hash | 精确字节标识、缓存与校验 | `sha256:...` |
| target | AOT/ELF 架构与 ABI | `x86_64-unknown-linux-gnu` |

文件名只用于存储：

```text
<module>.wasm
<module>.aot          # 包内部载荷，不是公开产物
```

同一逻辑模块可以同时拥有 wasm、AOT 和 ELF 产物；模块名不编码形态、架构或哈希。

## qzc.meta

`qzc.meta` 是版本化运行元数据，嵌入 wasm，并由 `wamrc --emit-custom-sections=qzc.meta` 保留进 AOT。

首版采用 UTF-8 JSON，字段包括：

- `format` / `version`。
- module name、可选 version、entry。
- imports：module、name、签名。
- strings、fields、classes、funcs、lambdas。
- 可选 `interpJs`。
- 生命周期 ABI 版本。

元数据由 qzc 写入，由 qzjs loader 和 ELF 宿主读取。独立 wasm 不依赖旁路 JSON 文件。

JS 不能直接读取 wasm custom section。首版 qzjs `loader.js` 在生成时内嵌同一元数据，避免修改引擎 API；后续若 qzjs 提供标准 custom-section 读取能力，可改为运行时读取 `qzc.meta`。这是有意的包内元数据复制，不产生额外 sidecar。

## 独立 wasm 契约

独立 wasm 包含：

- TS 模块代码。
- QuickJS-ng 与 qzvm。
- `qzc.meta`。
- 初始化、入口、错误与 tick 导出。
- WASI guest 变体所需的平台 imports。

它不包含 WAMR、loader、qzjs、polyfill 或宿主实现。

外部依赖只有 imports。当前 WASI guest 的最小 import 面为：

```text
qz_host.fs_read
qz_host.drain
wasi_snapshot_preview1.clock_time_get
wasi_snapshot_preview1.fd_close
wasi_snapshot_preview1.fd_write
wasi_snapshot_preview1.fd_seek
wasi_snapshot_preview1.fd_fdstat_get
```

使用者必须提供名称、签名和语义都兼容的运行时。缺失或不兼容 import 时实例化失败；qzc 不补实现，也不静默回退 JS。

## qzjs 目录包

目录包是绑定 qzjs 运行环境的 JS + wasm 产物：

```text
main.qza/
├── index.json
├── loader.js
├── main.wasm
└── main.aot
```

约束：

- 使用 `libqzvm-qzjs.wasm`，不导入 WASI。
- 不包含 `qzvm.js`、`glue.js` 或元数据 sidecar。
- `main.aot` 是包内部机器码载荷，不是 qzc 公开产物。
- AOT 优先；AOT 架构、ABI 或版本不匹配时回退到 `main.wasm`。
- JS loader 只负责加载与生命周期，不承担 `qz.*` 动态语义。

`index.json` 记录：

- 包格式版本。
- module name、可选 version、entry。
- wasm/AOT 文件名与 SHA-256。
- AOT target、ABI、WAMR/qzvm 兼容版本。
- 是否允许 AOT → wasm 回退。

首版路径约定：从包目录执行 `qzjs loader.js`。当前 qzjs 不暴露可靠的 `__filename` / `import.meta.url`，loader 使用相对于当前工作目录的 `index.json`。后续可为 qzjs 增加通用 script-path 能力，再移除该约束。

加载顺序：

1. 读取并校验 `index.json`。
2. 读取 `main.wasm` 与 `main.aot`。
3. `WebAssembly.instantiate(main.wasm, {}, {aot: main.aot})`。
4. 调用 `qz_create`。
5. 写入字符串表、类元数据、字段表。
6. 有 `interpJs` 时调用内嵌 qzvm 的 `qz_eval`。
7. 调用 `__module_init`。
8. 调用入口。
9. 驱动 `qz_tick`，调用 `qz_destroy`。
10. 任一步失败返回非零退出码。

## ELF 契约

ELF 是绑定运行机器的可执行程序：

- 内嵌合并模块的 AOT。
- 内嵌 WAMR AOT loader/runtime。
- 包含 native main、WASI/`qz_host.*` 最小实现、libc/startup。
- 不内嵌 wasm 解释执行回退。
- AOT 加载或初始化失败直接退出非零。

ELF 不使用 JS loader，也不需要 sidecar。qzc 只保证产物按声明目标构建，不保证任意机器可运行。

## qzc / qzjs 复用

| 部分 | qzc | qzjs | 复用方式 |
|---|---|---|---|
| `compileTS` | 使用 | 不使用 | qzc 内部库 |
| qzvm C 源码 | 编入 guest | 执行 guest | 同一源码与 ABI |
| guest 变体 | 选择并合并 | 加载执行 | 共享构建目标 |
| WAMR | `wamrc`、ELF runtime | AOT/wasm loader | 同版本、同配置 |
| `qzc.meta` | 写入 | loader 读取 | 同一格式与测试 |
| 生命周期导出 | 生成/校验 | 调用 | 同一 ABI |
| `qz_host.*` / WASI | ELF 宿主实现 | qzjs 宿主实现 | 同签名，不同底层 |
| loader 模板 | 生成 | 执行 | 同一模板与 corpus |

建议同一次 CMake 构建同时产出 qzc、qzjs 和 guest 变体，锁定同一 WAMR/WASI 配置，避免“qzc 生成的 AOT 无法被 qzjs 加载”的版本漂移。

## 错误与诊断

- 缺少 `wamrc`、`wasm-merge`、guest 产物或必要头文件时，构建阶段失败并指出缺失工具。
- emitter 不支持的语法必须 fail-closed，不静默生成错模块。
- async/generator 等解释回退源码进入 `qzc.meta`，由内嵌 qzvm 的 `qz_eval` 执行。
- 合并后不得存在 `qz.*` imports。
- qzjs 包不得存在 WASI imports 或 `qzvm.js`。
- 元数据版本、ABI、target 或哈希不匹配时拒绝加载。
- qzjs 包 AOT 失败可回退 wasm；ELF 不回退。
- loader/入口异常必须传播为非零退出码，不能只打印错误后返回 0。

## 验证

- 基础 TS 类型擦除、数值、字符串、对象、类、闭包行为。
- 独立 wasm 是合法单文件，包含 `qz_create` 等 qzvm 导出，`qz.*` 已内联。
- 独立 wasm 的 imports 与 `qzc.meta` 清单一致。
- qzjs 包从干净目录运行，无 sidecar，AOT 优先，破坏 AOT 后回退 wasm。
- qzjs 包无 WASI imports、无 `qzvm.js`。
- async/generator 回退经内嵌 `qz_eval` 真实运行。
- ELF 直接运行，argv/stdout/退出码符合契约。
- 缺失工具、损坏元数据、未知入口、import 不兼容均有明确失败。
- 选择性提交后推送分支、开 PR；未经用户要求不合并。

## 待用户确认

1. **入口参数**：首版支持无参 `main()`，还是必须支持 `main(args: string[])`。
2. **loader 路径**：首版接受“从包目录运行”，还是要求 qzjs 先增加通用 script-path 能力。
3. **ELF guest 变体**：建议复用 WASI guest，由 ELF 内置宿主实现 WASI；备选是无 WASI guest。
4. **wasm2c 时序**：建议首版只实现 WAMR，wasm2c 作为后续同层原生后端。
