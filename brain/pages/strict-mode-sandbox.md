---
id: strict-mode-sandbox
title: "严格模式（strict mode）——安全运行第三方代码"
category: decision
status: active
tags: [security, sandbox, P2]
created: "2026-10-01T06:59:16"
updated: "2027-01-03T01:51:39"
---

<!-- compiled_truth -->
# 严格模式（strict mode）——安全运行第三方代码

## 定位裁决

qzjs 是**引擎，不是沙箱**（qwrt-positioning：机制非政策）。严格模式是**引擎层 mechanism**——一个预设的安全边界开关，启用后可安全跑第三方/不可信 JS 代码。宿主选择是否启用（policy 在宿主），引擎不判断"该用哪档"。

## 严格模式行为（2027-01-03 更新）

| 缺口 | strict 行为 |
|---|---|
|fs|白名单：`fs_allowlist`（NULL 结尾绝对路径）命中才放行；文件精确匹配，目录经 realpath 规范化后允许子树；拒绝相对路径、`..`、符号链接逃逸和前綴误匹配；空/NULL 列表拒绝全部 fs；`localStorage` 持久化路径同样校验|
|processSpawn|仅允许 qzjs-rt（`binary_path` 被忽略）；进程控制只采用 Worker 模型，不实现 shell/execSync|
|env|白名单：只注入 `env_allowlist` 列出的 env 变量，非全量 environ|
|network|白名单：`net_allowlist`（NULL 结尾 `host:port`）；主机精确匹配（大小写不敏感，忽略一个尾点）或 `*.suffix` 仅匹配子域，端口精确；http/ws 默认 80、https/wss 默认 443；空/NULL/非法条目拒绝全部。C 边界 `qz_net_allowed` 在 `httpRequest`/`httpRequestStream`、`tcpConnect`、`tcpListen` 强制；Worker 不注册 TCP PAL（fetch 走 bridge 同样受限）|
|navigator.hardwareConcurrency|strict 模式返回 1，不暴露宿主拓扑|

## 配置接口（`qz_config_t`，ABI 6）

```c
int strict_mode;
const char *sandbox_root;          /* 兼容字段；fs 以 fs_allowlist 为准 */
const char *const *env_allowlist;  /* NULL 结尾 env 名列表 */
const char *const *fs_allowlist;   /* NULL 结尾绝对路径列表 */
const char *const *net_allowlist;  /* NULL 结尾 host:port 列表 */
unsigned hardware_concurrency;     /* 0=自动读 CPU 数，strict=1，>0=宿主值 */
```

C helper：`qz_config_set_strict`、`qz_config_set_sandbox_root`、`qz_config_set_fs_allowlist`、`qz_config_set_env_allowlist`、`qz_config_set_net_allowlist`、`qz_config_set_hardware_concurrency`。

- 一次性配置（不可由 JS 放宽）；ISOLATED 经 argv（`--fs-allow`/`--env-allow`/`--net-allow`）传给主RT，Worker 继承（进程 worker 经 argv，线程 worker 深拷贝）；`QZ_STRICT_ENV`/`QZ_STRICT_NET` 为 CLI 环境入口。
- 校验在 C 原语入口（`bridge_validate_path`、`qz_net_allowed`）执行，不能只靠 JS 包装。
- `localStoragePath()` 的 `QZ_LOCALSTORAGE_FILE`/HOME 路径纳入同一白名单。
- fetch 在 `httpRequestStream` 同步拒绝时以 TypeError reject（`whenBodyReady` deliver 捕获）；`serve()` 的 `tcpListen` 被拒时清理 `activeInstance`，不会卡死后续 `serve()`。

## 范围

- **纳入**：fs 白名单、processSpawn 限制、env 白名单、network 白名单（出站 HTTP/WebSocket/TCP 与监听）、localStorage 路径、hardwareConcurrency 降级。
- **不纳入**：完整 shell/进程控制（已明确不实现 shell）；DAP 调试器面、CTL 控制面（自带 LOCAL+SO_PEERCRED 档位）。
- 测试：`test/test_strict_mode_gtest.cpp`（白名单命中/拒绝、文件精确、目录边界、空列表、worker 继承、localStorage、内部全局不存在、net 匹配/HTTP 拒绝与放行/fetch reject）、`test/test_strict_network_e2e.sh`（真实 libuv CLI + Worker：默认拒绝、QZ_STRICT_NET 放行、未列端口仍拒、worker fetch 继承）。


## Timeline

- time: 2026-10-01T06:59:16
  kind: decision
  summary: "Created this page: 严格模式（strict mode）——安全运行第三方代码"
  source: created via brain create-page
  affects: [strict-mode-sandbox]

- time: 2026-10-01T07:33:40
  kind: decision
  summary: "严格模式实施完成。两个实施决策（偏离原 spec）：1) strict 下拒绝相对路径，只接受 sandbox_root 内绝对路径——下游 uv_io_* 按进程 CWD 解析相对路径，若校验层脑补 root-relative 放行会导致「校验过、读不到」的语义不一致；绝对路径契约显式无歧义。2) ISOLATED 模型下 strict 配置经环境变量 QZ_STRICT_SANDBOX/QZ_STRICT_ENV 从父进程传给 qzjs-rt 子进程（子进程 exec 自己重建 rt，不继承父 cfg；exec 保留 environ，无需改 argv 协议）。验证：strict 下 root 内绝对路径读写 OK / 越界绝对 DENY / 相对 DENY / env 白名单 3 变量（对照非 strict 全量 92）；ctest 28/28 全绿。processSpawn strict（exe=NULL→默认 qzjs-rt 解析）已编译+审查，JS 层不暴露 Worker 无法触发冒烟"
  affects: [strict-mode-sandbox]

- time: 2026-10-01T07:54:46
  kind: decision
  summary: "CI 实证踩坑并修复：strict 限根用的 realpath()/dirname() 属 XSI 非纯 POSIX，CMakeLists 给 target 加 _POSIX_C_SOURCE=200809L 时 stdlib.h/libgen.h 不声明它们，-Werror=implicit-function-declaration 下首次 CI 20 个 job 红。本地 build 目录无该宏故隐式通过（本地测不出）。修：bridge.c 头部 #define _XOPEN_SOURCE 700（XSI+POSIX.1-2008 超集），须在任何头文件之前。教训：特性测试宏相关的编译问题只在带该宏的构建（test 目标/CI）暴露，本地默认构建测不出来——改用 C99+POSIX 特性时必须验 CI 配置。修复后 CI 29/29 全绿（含 asan/ubsan/feature-matrix/wamr/wasm3/polyfill-* 等全部配置）"
  affects: [strict-mode-sandbox]

- time: 2026-10-01T10:27:10
  kind: decision
  summary: "生产级还债：①公共 C API ABI 版本化——qz_config_t 头部加 uint32_t struct_size + uint32_t abi_version（新增字段只尾追加），qz_create 在整块拷贝前校验 abi_version==QZ_ABI_VERSION 且 struct_size==sizeof(qz_config_t)，不匹配即拒绝并 stderr 诊断。本轮加 strict_mode 三字段引入的越界读风险（rt->config=*config 按库侧 sizeof 读老宿主栈尾）变为显式失败。新增公共符号 qz_abi_version()（宿主启动时核对编译期宏）+ qz_config_init()（封装 struct_size/abi_version 填充，替代 = {0}）。约定：= {0} 零初始化现在被拒（有意——让忘了声明版本的开发期立即暴露，非静默按旧布局跑）。cli.c 3 处 + examples 3 处改用 qz_config_init。ABI 断裂点文档化。②SECURITY.md + docs/guide/security.md + docs/zh/guide/security.md 三处更新：把 strict mode 写入威胁模型（Out of scope 改为'默认放开，宿主可 opt-in 严格模式收紧'）+ 新增'严格模式——运行不可信脚本'章节（三能力对比表 + 启用代码示例 + 不覆盖范围）。修复前安全评审者读 SECURITY.md 会得出'本运行时无 fs 边界'的错误结论。验证：ctest 28/28 + examples 3 个跑通（qz_config_init 路径）"
  affects: [strict-mode-sandbox]

- time: 2026-10-01T10:57:05
  kind: decision
  summary: "严格模式回归测试落地：新增 test/test_strict_mode_gtest.cpp（5 用例，全 mock_libuv 下可测——判定在 bridge_validate_path 纯 realpath 逻辑，越界路径建 Promise 前就 reject，走不到 uv stub）。覆盖：根内绝对路径放行 / 根外绝对路径拒绝 / '..' 逃逸拒绝 / 相对路径拒绝 / 默认（非 strict）模式不误伤。每个 fs 用例配「非 strict 同路径」对照，防门控误伤既有宿主。有效性已用变异测试证明：临时短路 bridge_validate_path 的 strict 检查后 AbsoluteEscapeDenied 立即变红。踩坑：host_poll_until_value 是子串匹配，期望值不能带 JS 单引号（'ok' 应写 ok）——带引号导致全部用例跑满 5s 超时才失败。顺带修 ABI 迁移遗漏：test_host.h + 6 个 gtest 文件的 qz_config_t = {} 零初始化（现在被 ABI 门控拒绝），含 test_queue_gtest 的 new qz_config_t()（C++ value-init，grep = {} 漏掉）。clean rebuild 后 ctest 从 22 failed 修到 29/29。"
  affects: [strict-mode-sandbox]

- time: 2026-12-27T01:04:01
  kind: decision
  summary: "严格模式 fs 由 sandbox_root 前缀改为 fs_allowlist 白名单（文件精确/目录子树，realpath，相对路径拒绝，空列表拒绝全部）；localStorage 持久化路径纳入校验；qz_config_t 新增 fs_allowlist + hardware_concurrency（ABI 5）与配置 helper；ISOLATED argv 透传、worker 继承；navigator.hardwareConcurrency 只读快照，strict 返回 1。"
  source: "2026-12-24 实现与测试"
  affects: [strict-mode-sandbox, qzvm-qzjs-layering]

- time: 2026-12-27T01:04:01
  kind: decision
  summary: "严格模式 fs 改为 fs_allowlist 白名单并纳入 localStorage；新增 hardware_concurrency 配置与 ABI 5；worker/ISOLATED 传播已接"
  source: "2026-12-24 实现"
  affects: [strict-mode-sandbox]

- time: 2026-12-27T01:05:40
  kind: decision
  summary: "修正重复 Timeline，保留严格模式白名单与配置说明"
  source: "2026-12-24 文档整理"
  affects: [strict-mode-sandbox]

- time: 2026-12-28T00:17:43
  kind: note
  summary: "内部全局收口完成：__native__/__native_inject__ 与 __qz_* 内部符号从用户全局移除（测试构建白盒镜像；引擎 __qz_async_context__ 例外）。全量离线测试通过。"
  source: "2026-12-24 收口验证"
  affects: [strict-mode-sandbox, qzjs-qzvm-wasm-node-boundary]

- time: 2027-01-03T01:51:39
  kind: decision
  summary: Rewrote compiled_truth to the new best understanding
  source: strict net allowlist implementation
  affects: [strict-mode-sandbox]

- time: 2027-01-03T01:51:39
  kind: decision
  summary: "新增严格模式网络白名单 net_allowlist（ABI 6）：C 边界 httpRequest/httpRequestStream/tcpConnect/tcpListen 强制；IPv4/IPv6/通配/默认端口/空表 fail closed；argv/--net-allow + QZ_STRICT_NET + 进程/线程 worker 继承；fetch 同步 TypeError reject 与 serve 监听失败清理 activeInstance；gtest 20 项 + 新 e2e 通过。"
  source: "test_strict_mode_gtest + test_strict_network_e2e.sh"
  affects: [strict-mode-sandbox]
