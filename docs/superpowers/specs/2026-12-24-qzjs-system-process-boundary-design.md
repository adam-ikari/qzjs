# qzjs 公开面、内部实现与 node-compat 虚拟进程系统设计

> 状态：已实现（2026-12-24；实现细节与剩余已知项见各节）
> 日期：2026-12-24
> 范围：qzjs 公开 JS API 边界、内部实现暴露面收敛、严格模式配置、node-compat 虚拟进程系统；平台只考虑 Linux。

## 1. 意图与原因

qzjs 是遵循 WinterTC（ECMA-429）与明确公开 API 的嵌入式 JavaScript 运行时，不承诺 Node 兼容。`examples/node-compat/` 只是项目早期运行 Node 生态包的可选、可替换适配层，不是 qzjs 的 API 承诺面。

当前需要解决：

1. `globalThis.__native__` 暴露了内部 pal 对象，扩展初始化、CLI、qzc loader 与 `node-compat` 都在读取。
2. 严格模式 fs 目前只是 `sandbox_root` 子树放行，不是白名单；`localStorage` 持久化路径未纳入校验。
3. `node-compat` 依赖内部对象，部分 `child_process` API 直接报“不支持”，缺少自洽的模拟进程系统。
4. 运行时配置与消息来源缺少可信通道和来源标记。

## 2. 范围、非目标与反目标

### 目标

- qzjs 公开面保持标准优先：WinterTC/W3C 标准 API + 必要的宿主配置；不为 node-compat 扩一套 Node 形状 API。
- `navigator.hardwareConcurrency` 保持标准只读属性，值来自启动配置或 Linux 启动快照。
- 严格模式只走白名单：fs 只允许 `fs_allowlist` 命中路径，env 只用 `env_allowlist`，进程控制只采用 Worker 模型。
- `__native__` / `__native_inject__` 及内部 `__qz_*` 实现符号不再暴露给用户 JS。
- 宿主与 qzjs 只通过 host→JS `postMessage` 通信时，宿主可信消息可下发运行时配置；JS→宿主消息始终按不可信输入处理。
- node-compat 用纯 JS 虚拟进程系统模拟 Node 进程模型；JS 子进程以 qzjs `Worker` 为底层；完全不实现 shell。

### 非目标

- 不实现完整 Node.js 兼容；不承诺原生 addon/N-API。
- 不实现 shell：不调用 `/bin/sh`，不做 shell 语法、管道、重定向、通配符、引号展开或内建命令解释。
- 不新增 `qzjs.system`、`qzjs.stdio` 等平台系统扩展；qzjs 不为 node-compat 补宿主事实 API。
- 不把 node-compat 编入 qzjs 内核、`src/polyfill`、`src/qzvm`、`libqzvm*.wasm` guest 或 AOT 目标。
- 当前不覆盖 Windows/RTOS/wasm guest 的宿主系统面。

### 反目标

- 不允许 node-compat 读取 `__native__`/PAL 对象或依赖内部头文件。
- 不允许 JS 伪造 host→qzjs 配置消息或读取保留配置通道。
- 不允许运行时配置通过 JS→宿主消息改变安全边界。
- 不用当前消费者存在与否作为 API 必需性的唯一依据；必需性由系统能力完备性决定，但本轮不增加新平台 API。

## 3. 约束

- 平台只考虑 Linux；`sysconf`、`/proc`、`getuid` 等宿主信息可用。
- 配置统一走 `qz_config_t` 结构体，不新增配置文件协议；宿主运行时配置走可信 host→JS `postMessage` 保留通道。
- 公开 C ABI 版本入口为 `QZ_ABI_VERSION`；新字段只尾追加。
- 严格模式不可由 JS 放宽；安全校验在 C 原语入口执行，不能只靠 JS 包装。
- qzjs/qzvm/wasm/node-polyfill 边界以 `docs/architecture/qzvm-qzjs-layering.md` 为准。

## 4. 方案选择

### 方案 A：按消费者最小补 API（未选）

按 Next/pi 当前用到的缺口补 API，兼容层继续读内部对象。问题：必需性随消费者漂移，内部暴露保留，严格模式不完整。

### 方案 B：把 Node 形状镜像进 qzjs（未选）

公开 `qzjs.process` 等 Node 模型。问题：偏离 WinterTC/W3C 风格，鼓励兼容层 API 扩张。

### 方案 C：标准面 + 可信配置通道 + node-compat 纯 JS 虚拟系统（选中）

- qzjs 不新增平台系统 API；只修正标准 `navigator.hardwareConcurrency` 并增加严格模式 fs 白名单配置。
- 内部 pal/`__native__` 从 JS 可见面移除，扩展初始化用 C 侧内部句柄。
- node-compat 自建纯 JS 虚拟进程表与模拟系统；JS 子进程用 `Worker`；不实现 shell。

## 5. 配置设计（`qz_config_t`）

在 `qz_config_t` 尾部追加：

```c
/* strict 模式 fs 白名单：NULL 结尾的绝对路径数组；NULL/空列表 = 拒全部 fs。
 * 条目为文件路径或显式目录前缀。第一版统一读写白名单。 */
const char *const *fs_allowlist;

/* navigator.hardwareConcurrency 快照来源：
 * 0 = 自动（Linux 启动时读一次 sysconf(_SC_NPROCESSORS_ONLN)）
 * >0 = 宿主指定值；navigator.hardwareConcurrency 只读。 */
unsigned hardware_concurrency;
```

配套 C helper（仅字段赋值/生命周期声明，不接管内存）：

```c
void qz_config_set_fs_allowlist(qz_config_t *cfg, const char *const *paths);
void qz_config_set_hardware_concurrency(qz_config_t *cfg, unsigned value);
```

- `QZ_ABI_VERSION` 递增；新字段尾追加，`qz_config_init()` 清零，旧 `struct_size` 不匹配直接拒绝。
- 白名单数组由宿主保证在 `qz_create()` 返回前有效，与 `initial_script`/`env_allowlist` 生命周期约定一致。
- ISOLATED 模式需通过现有启动通道把 `fs_allowlist`/`hardware_concurrency` 传给主 RT 子进程；Worker 继承同一配置。

## 6. 严格模式安全模型

安全模型不扩成多层框架，收敛为三层：

1. **信任边界**：宿主可信；JS/Worker 不可信。只有宿主能更改配置。
2. **执行层**：能力检查集中在 C 原语入口（fs、env、Worker、资源限制、网络）；不依赖 JS 层最终校验。
3. **配置层**：`qz_config_t` 是启动来源；可信宿主通过 host→JS `postMessage` 保留通道更新允许的运行时配置；快照由 C 侧持有。

Slash 具体语义：

- strict 模式 fs 只命中 `fs_allowlist`；`sandbox_root` 不再表示“整棵子树放行”。路径先 realpath 规范化，拒绝相对路径、`..`、符号链接逃逸与前缀误匹配（`/allow` 不匹配 `/allowevil`）。
- 所有 fs 入口（sync/async、fd 级操作、创建文件的父目录、rename 源/目标、`localStorage` 持久化路径）共享同一校验。
- strict 模式 env 只注入 `env_allowlist`；Worker 可创建但不能超过父运行时能力。
- strict 模式不提供真实 shell/任意宿主进程能力；`pal.execSync`、`pal.kill` 删除。
- 网络出站、内存/CPU 限制作为独立能力位管理，不混入 fs 白名单。

## 7. 公开 JS API 与内部暴露面

### 7.1 `navigator.hardwareConcurrency`

- 保持 W3C/HTML 标准只读属性；最小值为 1。
- 值为 `qz_config_t.hardware_concurrency` 的快照：0 时 Linux 启动读一次 `sysconf(_SC_NPROCESSORS_ONLN)`；strict 或读取失败返回 1。
- 不新增写接口或平台扩展。

### 7.2 移除内部可见面

- `globalThis.__native__`、`__native_inject__` 不再对用户 JS 暴露；polyfill 求值期的一次性参数和 C 侧内部句柄承载内部能力。
- 扩展初始化（`ext_compress.c`、`ext_crypto.c`、`ext_textcodec.c`）从 C 侧内部接口取 pal，不读全局 `__native__`。
- worker boot、CLI/bootstrap、qzc loader/kernel 不读 `globalThis.__native__`；内部 fs 通过内部 C 接口提供。
- `globalThis` 上内部 `__qz_*` 符号按此原则收敛；需要跨帧的内部协议由 C 侧队列/保留命名空间承载，不作为用户可见属性。
- 不改变 qzvm/wasm guest 边界：guest 仍只含 VM 核心 + 共享 `qz_text_encoding.c`；node-compat 不进入 guest。

## 8. host↔qzjs 消息与运行时配置

### 8.1 可信方向

- **host → qzjs**：可信。配置与运行时更新使用保留命名空间，例如 `{"qzjs":1,"config":{...}}`；C 层在派发用户 `onmessage` 前消费，用户脚本看不到也不能伪造。
- **qzjs → host**：内部来源可信，用户脚本来源按不可信数据处理；JS 只能提供 `payload`。

### 8.2 运行时配置字段

可通过可信 host→qzjs 消息更新的非安全/策略配置：

- `hardwareConcurrency`（更新后续快照；新 Worker 继承新值，已有 Worker 保持自己的快照）
- 日志级别、feature toggle 等宿主策略项
- 安全配置（`strict_mode`、`fs_allowlist`、`env_allowlist`）是否允许运行时更新需保持“只由可信宿主同步”，默认由 `qz_config_t` 固定；JS 不可改。

### 8.3 出站消息来源

出站消息由 C 层在发送点写入 `source` 和 `context`，不让 JS 填：

| 字段 | 取值 | 含义 |
|---|---|---|
| `source` | `runtime` / `crash` / `script` | qzjs 内部、崩溃/错误路径、脚本消息 |
| `context` | `main` / `worker` | 消息所属运行时实例；Worker 可带 id |

`source` 是唯一信任判据：`runtime`/`crash` 为内部来源，`script` 为不可信用户数据。`context` 用于路由与追踪，不参与信任判断。不默认增加 `kind`（js/ts/wasm）；需要时以后另加独立元数据，不改变 `source` 语义。

## 9. node-compat 虚拟进程系统

### 9.1 定位

- 纯 JS 实现于 `examples/node-compat/index.ts`；不读 `__native__`、不依赖内部头文件、不新增 C 代码。
- 所有 Node `child_process`/`process`/`os` API 有虚拟系统行为，不抛“not supported”。

### 9.2 虚拟进程表

每个虚拟进程记录：`pid`、`ppid`、`uid`、`gid`、`argv`、`cwd`、`env`、状态（`running`/`exited`/`killed`）、`exitCode`、信号、`stdin`/`stdout`/`stderr` 虚拟管道、消息通道。

- `process.pid`/`ppid`/`uid`/`gid`/`cwd`/`chdir`/`kill` 与 `os.*` 全部来自虚拟系统，不读取宿主真实信息。
- `process.memoryUsage`/`cpuUsage`/`resourceUsage` 返回虚拟进程账本的模拟值。
- JS 子进程用 qzjs `Worker` 承载：Worker 生命周期对应虚拟子进程生命周期，`terminate()` 对应 kill；Worker 不可用时虚拟进程进入确定性退出状态。
- 非 JS 命令只查虚拟可执行表；找不到按 shell 语义返回退出码 127。没有虚拟可执行项、没有 shell 解析、不调用 `/bin/sh`。
- 完全不实现 shell 语法、内建命令解释、管道、重定向、通配符或引号展开。

### 9.3 同步/流式

- `spawn`/`exec`/`execFile`/`fork` 异步驱动虚拟进程事件。
- `spawnSync`/`execSync`/`execFileSync` 同步推进虚拟进程到结束，返回 Node 形状结果，不阻塞真实宿主进程。
- `exec`/`execSync` 只是虚拟进程 API 的薄封装。

## 10. 本轮 API 审计发现（基线）

- `globalThis` 共 172 个 own names；内部泄漏包括 `__native__` 和 17 个 `__qz_*` 符号。
- `__native__` 上注册约 98 个内部 pal 函数，包含 fs 全量、进程/OS 事实、`execSync`、`kill`、worker/process 内部接口。
- 严格模式 fs 只是 `sandbox_root` 前缀范围；`pal.localStoragePath()` 未纳入 strict 校验；fd 级操作无独立白名单检查。
- `__native__` 读取点覆盖 `ext_compress.c`、`ext_crypto.c`、`ext_textcodec.c`、`ctx_orchestrate.c`、`worker-boot.js`、`cli.c`、qzc loader/kernel/fs shim、`examples/node-compat/index.ts`。
- node-compat 有 14 处 `g.__native__` 读取；`child_process.spawn`/`execFile`/`fork` 直接抛“not supported”，`spawnSync`/`execSync` 走真实 `popen`。
- 真实产物需求：Next standalone 业务代码无 `child_process`；pi-port 只有 Google Cloud provider 的 `gcloud` 查询和包管理器版本查询两个可选调用点。
- 文档偏差：`docs/js-api/index.md` 的“不支持 `requestAnimationFrame`”与运行时实际暴露不一致；`qzjs.evalScript`、`qzjs.asyncContext`、`qzjs.http2`、`qzContext`、`sqlite`、`grpc`、`protobuf`、`env` 的分类/入口不完整；`navigator.hardwareConcurrency` 文档写死为 `1`。

## 11. 验证

- 公开 API：`navigator.hardwareConcurrency` 配置值/自动值/strict 降级；`__native__`、`__native_inject__`、内部 `__qz_*` 不存在。
- 严格模式 fs：白名单命中/拒绝、前缀边界、符号链接逃逸、相对路径/`..`、创建文件父目录、fd 绕过、`localStorage` 路径、空列表拒绝全部、非 strict 不误伤。
- 配置：`qz_config_t` 新旧 ABI 校验、`fs_allowlist` 生命周期、ISOLATED 传递、Worker 继承、host→JS 配置消息消费且用户不可见。
- node-compat：spawn/exit/kill/wait/sync/stdio、Worker fork、未知可执行 127、无 shell 调用、所有 `child_process` API 不报“not supported”。
- 回归：`test_polyfill_gtest`、node-compat selftest/builtin-parity、Next standalone smoke、pi-port 主路径。

## 12. 留给实现者

- polyfill 模块拆分与 lazy 注册方式。
- 虚拟进程表调度与同步推进细节。
- 虚拟可执行表的初始条目（仅测试需要）。
- 文档与测试文件的具体拆分。
