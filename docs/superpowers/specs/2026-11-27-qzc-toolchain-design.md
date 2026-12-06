# qzc JS+wasm 工具链设计

状态：提案，待用户批准。  
日期：2026-11-27  
工作树：`feat/qzc-toolchain`，基于 `origin/master@c4ddb1727482a4d6934f4da20a9338cd2e9b6757`。

## 意图

`qzc` 是 TS→JS+wasm 编译入口，也保留现有 JS→QuickJS 字节码模式。TS 模式的职责止于**生成两个文件：薄 loader `<module>.js` 和内嵌 qzvm 的 `<module>.wasm`**。

AOT、ELF、C 和共享库都是 wasm 之后的部署后端，不属于 qzc。AOT 由其他工具链处理；C 生成由文档说明使用 wasm2c。

## 目标

- `qzc input.js -o output.bc` 旧行为保持不变。
- `qzc` 本体是 C 二进制，内嵌 qzvm 并创建 JS realm。
- JS 编译驱动、`compileTS`、emitter、合并驱动和 loader 生成都在 qzvm 内运行，不依赖 Node。
- TS 输出恰好 `<module>.js` 和 `<module>.wasm` 两个文件。
- JS 是薄生命周期 loader，不是业务代码，也不包含 `qzvm.js`。
- wasm 包含应用代码、QuickJS/qzvm 和 `qzc.meta`。
- 合并后 `qz.*` 变成模块内调用，不再作为对外 imports。
- 明确声明 module name、entry、imports、content hash 和 target。
- 对不支持语法、缺失工具和损坏元数据 fail-closed。
- qzc 与 qzjs 共用 qzvm 源码、guest 构建目标、元数据格式、生命周期 ABI 和宿主 import 契约。

## 非目标

- 不生成目录包或 `index.json`。
- 不生成用户产物的 AOT；运行期不调用 `wamrc`。例外：构建期可用 `wamrc` 把内部 encoder kernel AOT 后嵌入 qzc。
- 不生成 ELF、C、`.so` 或 bare-metal。
- 不调用 wasm2c 或 ELF C 编译器。
- 不单独发行除 JS+wasm 之外的运行产物。
- 不生成 `.meta.json`、`.strings.json`、`.interp.js` 等运行必需 sidecar。
- 不在 loader 中使用 `qzvm.js` 作为 `qz.*` 实现。
- 不把多模块 emitter + qzvm 作为最终形态。
- 不探测、准备或保证使用者的运行时环境。
- 不在任意 qzjs、OS 或 CPU 上承诺可运行。

## 约束

- qzjs 是引擎，不是 app；产物统一称 module/program。
- qzc 的完整外部依赖边界就是 wasm imports。
- qzjs guest 不得导入 `wasi_snapshot_preview1`，只保留 `qz_host.*` 或零平台 imports。
- AOT 不会消除 imports，只改变代码表示；但 AOT 不是 qzc 产物。
- 实现必须留在独立 worktree，不触碰主工作树的大量既有改动。
- 提交使用选择性 commit；性能数字只来自带 run ID 的 CI。

## 方案

### 候选

1. **qzc 包装现有 `build.js`**：保留第二套用户 CLI、Node 依赖和 sidecar，无法形成单一 JS+wasm 契约。否决。
2. **qzc 内嵌 qzvm，生成 JS+wasm**：编译器职责清晰，Node 与部署后端解耦，同一 wasm 可交给其他 AOT/native 工具。选定。
3. **qzc 生成目录包、AOT 或 ELF**：把部署后端塞进编译器，增加工具依赖和重复组合，违背第一性原理。否决。
4. **用 C 重写 emitter**：重复实现 tsc AST、类型分析和现有 wasm 发射器。否决；JS emitter 在 qzc 内嵌的 qzvm 中运行。

## 架构

```mermaid
flowchart LR
    CLI[qzc C binary] --> VM[embedded qzvm]
    VM --> DRV[JS compiler driver]
    DRV --> EM[compileTS emitter]
    EM --> RAW[emitter wasm]
    QZVM[no-WASI libqzvm guest] --> MERGE[wasm-merge]
    RAW --> MERGE
    MERGE --> META[embed qzc.meta]
    META --> WASM[module.wasm]
    META --> LOADER[thin loader.js]
```

qzc 不执行下游部署工具。消费同一 wasm 的流程：

```mermaid
flowchart LR
    WASM[qzc .wasm] --> ENGINE[wasm engine]
    WASM --> WAMRC[other toolchain: wamrc]
    WAMRC --> AOT[AOT payload]
    WASM --> WASM2C[wasm2c]
    WASM2C --> C[generated C]
    C --> NATIVE[native executable]
```

## qzc 内部职责

1. 解析 CLI。
2. 在 qzvm 中执行 JS 编译驱动。
3. 调用 `compileTS`，在临时目录生成 emitter wasm 与元数据。
4. 用 `wasm-merge` 合并 emitter wasm 与无 WASI 的 `libqzvm` qzjs guest。
5. 嵌入版本化 `qzc.meta`，生成模块身份、import 清单和内容哈希。哈希覆盖
   完整 wasm（含 meta），计算前把 `contentHash` 置为 64 个零字符，避免自引用。
6. 生成薄 loader JS，内嵌启动所需的元数据与 wasm 文件名。
7. 校验 wasm 结构、imports、exports、元数据和哈希。
8. 先用临时文件写完两个产物，提交前备份旧文件；任一步失败时恢复旧产物。
   两个独立的 rename 无法跨进程崩溃保证原子性，但正常失败路径不会破坏旧对。

`emitter.js` / `compileTS` 是 qzc 内部编译库，不再是用户工具入口。现有 `build.js` 在 bench、测试和文档迁移到 qzc 后删除。

## CLI 提案

```bash
# 旧模式保持不变
qzc input.js -o output.bc

# TS 模式：输出前缀对应两个文件
qzc main.ts -o dist/main

# 生成 dist/main.js 与 dist/main.wasm
```

公共选项：

- `--module-name <name>`：默认取入口源文件 basename，并与 `-o` 前缀一致。
- `--module-version <version>`：可选，不把版本编码进 wasm 语义。
- `--entry <name>`：默认 `main`；未指定入口时只执行模块初始化。
- `--debug`：保留调试信息，不改变运行语义。

不提供 `--guest`、`--output package`、`--output executable` 或 `--output aot`。TS 模式固定生成 qzjs guest。

## 模块命名

模块身份与物理文件名分离：

| 概念 | 作用 | 示例 |
|---|---|---|
| module name | 逻辑身份、诊断、入口命名 | `main` |
| module version | 发布版本，可选 | `1.2.0` |
| content hash | 精确字节标识、缓存与校验 | `sha256:...` |
| target | imports/guest 平台边界 | `qzjs` |

文件名只用于存储：

```text
<module>.js
<module>.wasm
```

同一逻辑模块可以针对不同工具链生成不同部署产物；qzc 文件名不编码架构或哈希。

## qzc.meta

`qzc.meta` 是版本化运行元数据，以 UTF-8 JSON 嵌入 wasm custom section。字段包括：

- `format` / `version`。
- module name、可选 version、entry、target。
- imports：module、name、签名。
- strings、fields、classes、funcs、lambdas。
- 可选 `interpBc` / `entryBc`：qzc 编译期用 `qz_compile` 生成的 QuickJS 字节码（base64）。
- 生命周期 ABI 版本。

wasm 不携带可执行的 JS 源文本。cycle 产生的 interp 绑定、片段和入口脚本在 qzc 内编译为字节码；loader 只调用 guest 的 `qz_eval_bytecode`，运行期不执行 `qz_eval` 的来源文本。

元数据由 qzc 写入，由 loader 或外部宿主读取。JS+wasm 不依赖旁路 JSON 文件。下游 AOT 工具如需保留该段，必须显式保留 `qzc.meta` custom section。

## JS loader

loader 仅负责生命周期：

1. 定位 sibling wasm。
2. 读取 wasm bytes。
3. 实例化 wasm 与 qzvm。
4. 写入 strings/classes/fields 等元数据。
5. 有 `interpBc` 时执行 `qz_eval_bytecode`。
6. 调用 `__module_init`。
7. 调用入口；`entryBc` 存在时同样执行字节码。
8. 必要时执行 `qz_tick`。
9. 完成或失败时调用 `qz_destroy`。

loader 不包含 TypeScript 业务代码、`qzvm.js` 或 `qz.*` 的 JS 回退实现。loader 异常必须传播为非零退出码。

## 独立 wasm 契约

wasm 包含：

- TS 模块代码。
- QuickJS-ng 与 qzvm。
- `qzc.meta`。
- 初始化、入口、错误与 tick 导出。
- qzjs guest 所需的平台 imports。

它不包含 WAMR、qzjs、loader、polyfill 或宿主实现。

### qzjs guest imports

qzjs guest 不导入 `wasi_snapshot_preview1`，只保留：

```text
qz_host.fs_read
qz_host.drain
```

或零平台 imports。使用者必须提供名称、签名和语义都兼容的 qzjs 宿主。缺失或不兼容 import 时实例化失败；qzc 不补实现，也不静默回退 JS。

## 下游文档

以下流程不属于 qzc，只在文档中说明。

### AOT

其他工具链消费 qzc 生成的 `<module>.wasm`，自行调用 `wamrc` 并保留 `qzc.meta`。qzc 不生成 `.aot`，也不把 AOT 作为唯一运行依据。

概念命令：

```bash
wamrc --emit-custom-sections=qzc.meta -o main.aot main.wasm
```

### wasm2c C/原生

1. 用 qzc 生成 JS+wasm。
2. 取 `<module>.wasm`，按 WABT wasm2c 文档生成 C。
3. 编译生成的 C、wasm2c runtime 实现和宿主代码。
4. 链接成原生程序。

概念命令：

```bash
wasm2c main.wasm -o main.c
```

具体 runtime 源文件、链接参数和平台 import 实现由 wasm2c 文档及宿主工程决定。qzc 不调用 wasm2c，也不生成 C。

### ELF

ELF 由下游宿主选择 WAMR AOT 或 wasm2c，并内嵌对应 runtime、native main 和平台实现。qzc 不生成 ELF，也不保证其运行环境。

## qzc / qzjs 复用

| 部分 | qzc | qzjs | 复用方式 |
|---|---|---|---|
| `compileTS` | 在 qzvm 内使用 | 不使用 | qzc 内部库 |
| qzvm C 源码 | 编入 guest | 执行 guest | 同一源码与 ABI |
| qzjs guest | 合并进 wasm | 实例化 | 同一构建目标 |
| AOT | 仅构建期内部 kernel | 不生成 | 其他工具链 |
| wasm2c | 不调用 | 不使用 | 下游原生后端 |
| `qzc.meta` | 写入 | loader 读取 | 同一格式与测试 |
| 生命周期导出 | 生成/校验 | 调用 | 同一 ABI |
| `qz_host.*` | 只声明 imports | 宿主实现 | 同签名 |
| loader 模板 | 生成 | 执行 | 同一模板与 corpus |

建议同一次 CMake 构建提供 qzc、qzjs 和 guest 变体，锁定同一 qzvm/ABI 契约，避免版本漂移。

## 错误与诊断

- 缺少 `wasm-merge`、qzjs guest 产物或内部 qzvm 编译资源时，构建阶段失败并指出缺失项。
- `QZ_QZC_TS=ON` 构建要求 `wamrc`（`PATH` 或 `WAMRC`）；运行期不要求。qzc 运行时不要求 wasm2c、Node 或 ELF C 编译器。
- emitter 不支持的语法必须 fail-closed，不静默生成错模块。
- async/generator 等解释回退源码在 qzc 编译期转为字节码进入 `qzc.meta`，由内嵌 qzvm 的 `qz_eval_bytecode` 执行。
- 合并后不得存在 `qz.*` imports。
- qzjs guest 不得存在 WASI imports；imports 必须与 `qzc.meta` 清单一致。
- 元数据版本、ABI 或哈希不匹配时拒绝加载。
- 任一步构建或校验失败返回非零退出码。

## 验证

- 旧 JS→QuickJS 字节码行为不回归。
- qzc TS 模式在不安装 Node 的环境运行。
- 基础 TS 类型擦除、数值、字符串、对象、类、闭包行为。
- 输出恰好两个文件 `<module>.js` 与 `<module>.wasm`，无目录、index 或 sidecar。
- wasm 是合法单文件，包含 `qz_create` 等 qzvm 导出，`qz.*` 已内联。
- wasm 的 imports 与 `qzc.meta` 清单一致。
- qzjs guest 无 WASI imports。
- loader 不含 `qzvm.js` 或 `qz.*` JS 回退实现。
- async/generator 回退经内嵌 `qz_eval` 真实运行。
- loader 能定位 sibling wasm 并完成生命周期。
- 缺失工具、损坏元数据、未知入口、import 不兼容均有明确失败。
- 选择性提交后推送分支、开 PR；未经用户要求不合并。

## 待用户确认

1. **loader 路径**：首版接受从输出目录运行，还是先为 qzjs 增加通用 script-path 能力。
2. **入口参数**：首版支持无参 `main()`，还是必须支持 `main(args: string[])`。
