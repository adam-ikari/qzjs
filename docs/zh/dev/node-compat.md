---
title: Node 兼容层
description: 兼容层如何只用 qzjs 公开的 JS API 在 qzjs 上运行 Next 工程。
---

# Node 兼容层

qzjs 本身不兼容 Node，也不会兼容 Node。Node 兼容是 **qzjs + 兼容层** 的效果：兼容层是一个可替换的消费者，运行在 qzjs 之上，不进入 qzjs 内核。

## 契约

- 兼容层只使用 qzjs 的 **JS API**：`globalThis.qzjs`（fs、storage、http2 等）、`navigator`、`fetch` / `serve`、`sqlite`、`Worker`、timer，以及 W3C File System。
- qzjs 不提供公开的 C ABI 给兼容层；C 侧接口属于宿主嵌入与内部实现。
- 兼容层不使用内部头文件。
- 只有 qzjs 的公共 C ABI（`qz_config_t` / `QZ_ABI_VERSION`）有版本承诺；兼容层自己的约定（模块面、事件循环语义）属于兼容层的承诺，与 qzjs 的 ABI 无关。

## 边界

- **不属于 qzjs 内核**：兼容层位于内核（`src/host`、`src/io`、`src/control`、`src/ext`）、WinterTC polyfill bundle（`src/polyfill/src/**`）与 qzvm（`src/qzvm/**`）之外；不新增 C 代码。种子实现是 `examples/node-compat/index.ts`。
- **不属于 wasm/AOT**：不编入 `libqzvm.wasm` 或 `libqzvm-qzjs.wasm`，也不是 AOT 目标。它只在具备 qzjs 公开 JS API 的环境运行；没有该公开面的 AOT guest 不在范围内。
- **只用公开 JS API**：可以使用 WinterTC 全局与 `globalThis.qzjs`（`fs`、`storage`、`http2`、`evalScript`、`asyncContext`），不得读取内部 `__native__`/PAL 对象或内部头文件。公开面缺失的宿主事实必须先提升为公开 `qzjs` JS API（或在兼容层降级），不能从内部读取。
- **已知偏差（审计 2026-12-24）**：`examples/node-compat/index.ts` 当前仍直接读取 `g.__native__`：`pid`/`ppid`/`execPath`/`kill`/`getuid`/`getgid`/`cwd`、`os.*` 宿主事实（`cpuCount`/`freemem`/`totalmem`/`uptime`/`machine`/`version`）、`memoryUsage`/`cpuUsage`/`resourceUsage`、`writeStdout`/`writeStderr`、`execSync`。这违反上述边界，待这些能力公开到 `qzjs` JS API 后移除。

## 兼容范围

只兼容 Node 的 **JS API 面**，不承诺完全兼容 Node。判据是 Node 文档里 JS 可见的内建模块与行为：模块导出、参数、返回值、错误码、事件顺序。

不承诺的部分：V8 内部与 `v8` 的堆统计细节、C++ 绑定与 `process.binding`、进程/线程模型、性能特征、未文档化行为。兼容度按模块计分，结论由同一产物在 qzjs 上回归得出，不用「兼容 Node」作为整体表述。

## 不提供的能力

- **不提供加载 `.so` / `.node` 的 API**。原生 addon 依赖平台与架构，违反 qzjs 跨平台的定位。
- N-API 是 C ABI，在只有 JS API 的公开面上无法实现；它不在兼容层范围内。
- `require("./x.node")` 必须响亮失败（`ERR_DLOPEN_FAILED`），不静默返回空模块。
- V8/NAN addon、inspector、`vm` 的 V8 专属行为、`v8` 堆统计同样不支持，调用即报错。

## 兼容层覆盖范围

纯 JS 的 Node 语义，全部基于 qzjs JS API 实现：

| Node 面 | 实现来源 |
|---|---|
| `fs` / `path` / `url` / `util` / `events` / `stream` | 纯 JS；fs 建在 `qzjs.fs` 上：异步面转调 W3C File System，同步面用 qzjs 的同步原语 |
| `http` / `https` / `net` / `dns` | `fetch` / `serve` / `qzjs.http2` / TCP 能力 |
| `crypto` | WebCrypto 与 qzjs 哈希能力 |
| `zlib`（流式） | `CompressionStream` / `DecompressionStream`（gzip、deflate、deflate-raw）；同步与一次性入口直接报错，因为宿主 API 是异步的 |
| `sqlite` | `sqlite` 全局 |
| `worker_threads` | `Worker` + MessagePort |
| `timers` / `setImmediate` / `process.nextTick` | 兼容层事件队列与微任务语义 |
| `AsyncLocalStorage` / `async_hooks` | 兼容层上下文栈 |
| `require` / ESM 加载器 / `node_modules` 解析 | 基于 `qzjs.fs` 的运行时模块系统 |
| `process` / `Buffer` / `global` | 纯 JS 补齐 |

## 真实目标：Next 工程

验收目标是仓库里的 `examples/next-app`（真实 Next 脚手架工程）。

对 Next 工程只做最小修改：

```js
// next.config.mjs
output: "standalone",              // 纯 JS 的独立服务端入口
images: { unoptimized: true },      // 运行期不加载 sharp（原生模块）
```

- `next build` 在 Node 里执行（构建期使用 `@next/swc`）。
- 运行期由 qzjs 承担：`.next/standalone/server.js` 是纯 JS，产物中没有 `.node` 文件。
- 后续适配全部在兼容层内完成，不再修改 Next 工程源码。

## 工作方法

1. 用 esbuild 预打包 `.next/standalone/server.js`，`--external:node:*`，得到完整静态依赖清单。
2. 在 qzjs 上运行同一份产物，第一处失败就是下一个要实现的能力。
3. 每补一个模块，用同一份 Next 产物回归。
4. 兼容度按模块计分，不拿“看起来能跑”当结论。

已知的服务端入口直接依赖（采样自 Next 16.5.1 standalone 产物）：

```
crypto, node:stream, node:zlib, path, util
```

运行期还会动态 require 更多内建模块（`http`、`fs`、`events`、`buffer`、`process` 等），因此完整清单以预打包结果为准。

## 同步 fs

Node 的模块加载、配置读取和大量服务端代码在调用点需要同步文件访问（`readFileSync`、`existsSync`、`openSync` 等）。W3C File System 只有异步打开句柄，同步访问句柄的获取本身是异步的，兼容层不能从异步 API 造出同步语义。

因此 qzjs 公开一组同步原语（`qzjs.fs` 的 sync 面），C 层只提供能力：

- 路径级：`statSync` / `lstatSync` / `mkdirSync` / `readdirSync` / `unlinkSync` / `rmdirSync` / `renameSync` / `realpathSync` / `readlinkSync` / `symlinkSync` / `linkSync` / `chmodSync` / `utimesSync` / `fchmodSync` / `futimesSync` / `accessSync` / `existsSync`
- 内容级：`readFileSync` / `readFileBinarySync` / `writeFileSync`
- fd 级：`openSync`（flags 字符串或数字、mode）/ `closeSync` / `readSync` / `writeSync` / `preadSync` / `pwriteSync` / `ftruncateSync` / `fsyncSync` / `fstatSync` / `sizeSync`

Node 的参数形状、默认值和错误码由兼容层实现，qzjs 不提供 Node 语义。

## JS 栈深度

QuickJS 的 JS 栈预算是 `JS_DEFAULT_STACK_SIZE`（1MB），每次 JS 调用都从这段预算里扣。普通递归约 1064 层就抛 `RangeError: Maximum call stack size exceeded`，Node 在同一台机器上约 12288 层。最小复现与度量是 `examples/node-compat/stack-depth-probe.js`（二分出最大深度）：

```sh
build/qzjs examples/node-compat/stack-depth-probe.js   # r(1200): RangeError / max depth 1064
node      examples/node-compat/stack-depth-probe.js   # r(1200): ok        / max depth 12288
```

qzjs 的 JS 线程由 libuv 创建，线程栈默认取 `RLIMIT_STACK`（本机 8MB），所以 1MB 预算只用了线程栈的 1/8。要用更深的递归（Next 的渲染管线），配置 `-DQZ_JS_STACK_SIZE=<bytes>`（CMake 选项，Release 默认不变）：

```sh
cmake -S . -B build -DQZ_JS_STACK_SIZE=4194304 && ninja -C build qzjs
build/qzjs examples/node-compat/stack-depth-probe.js   # r(1200): ok / max depth 4341
```

代价：预算只是引擎的检查上限，**不预留内存**。线程栈在提高预算之前就按 `RLIMIT_STACK` 预留好了，空闲线程的 RSS 不变；只有真正递归更深的线程才会多提交栈页（4MB 对 1MB 最坏多约 3MB RSS）。前提是预算必须明显小于线程栈（原生帧也占同一段栈）：`RLIMIT_STACK` 较小（或 musl 的 2MB 回退）时不要提高，或先用 `uv_thread_create_ex(UV_THREAD_HAS_STACK_SIZE)` 显式指定线程栈。sanitizer 构建已在 `qz_runtime_init` 里固定 4MB。

## 当前进度（2026-12-18）

- `examples/next-app` 用 Next 16.5.1 构建出 `.next/standalone`。
- 可重复回归入口：`QZJS=build_rt/qzjs node examples/node-compat/next-standalone-smoke.mjs`（需要真实 I/O 的构建：mock-libuv 版没有 `serve()`/TCP；esbuild 打包 + 在 qzjs 上启动，`/`、`/about`、`/api/hello`、动态路由 `/greet/qz`（params 为 promise）、流式页 `/stream`（Suspense）、`/inspect`（请求级 `cookies()` / `headers()`）、`/search?q=hi`（searchParams 为 promise）、`/redirect`（服务端重定向，跟随到 `/about`）、`/meta`（`generateMetadata`）、`/counter`（客户端组件在服务端渲染）、流式 route handler `/api/stream` 、`/mw`（middleware，按响应头 `x-mw` 检查）与 `/isr`（增量缓存，按 `x-nextjs-cache: HIT` 检查）全部返回 200 且正文含预期文本，`/nope` 与 `/notfound`（页面内 `notFound()`）返回 404、`/boom` 返回 500 错误页，五个并发的 `/greet/qz` 渲染大小一致，POST `/api/echo` 返回收到的 JSON body、server action 表单提交最终落在 `/about?n=42`，`/api/big` 的 1 MiB 二进制 body 原样返回，`/` 引用的第一个 `/_next/static` chunk 也返回 200 才通过；失败打印第一处错误与诊断）。`SMOKE_ROUTES` 可覆盖要检查的路由；`SMOKE_ORACLE=1` 还会在 Node 上跑同一 standalone 入口，要求所有 GET 正文一致（引擎相关的错误 digest 会被归一化，见下）；脚本按部署方式同步 `.next/static` 到 `server.js` 旁。
- 只测兼容层的回归：`node examples/node-compat/selftest.mjs` 把 `selftest.cjs` 与兼容层一起打包后在 qzjs 上运行（nextTick 实参透传、Writable finish、PassThrough 管道、目录 require、Buffer 编码、fs 回调）。不需要 Next 构建，mock-libuv 的 qzjs 也能跑。
- 与 Node 对拍的回归：`node examples/node-compat/builtin-parity.mjs` 在 Node 与 qzjs 上跑同一组用例并逐行比较（path、url、querystring、string_decoder、util、events、assert、buffer）。它与兼容层自测都已注册为 ctest 目标（`node_compat_builtin-parity`、`node_compat_selftest`，找到 Node 时）；没有 esbuild 时以 77 退出，ctest 记为 skipped。 同一组驱动也可以在真实 I/O 的 ISOLATED 构建上跑：`QZJS=build_rt/qzjs`（204 条对拍与 Node 一致、2 条已知差异；自测输出 `node-compat-selftest: OK`）。
- 兼容层与 Next 的加载顺序已固定：`require` 在兼容层最前面安装，readable-stream 推迟到 stream 段加载（它在加载期 require buffer/events/string_decoder/process/stream）。
- standalone server 已在 qzjs 上启动：`/`、`/about`（预渲染页面）与 `/api/hello`（动态 route handler）都返回 200。剩余缺口按同一产物继续回归。
- 兼容层已覆盖：Buffer（hex/base64/latin1）、path、url、util、assert、string_decoder、os、timers、module、process 事件与流字段、fs 同步与异步面、stream、http/https、net/tls/vm/v8/inspector/tty/dns/querystring/async_hooks 形状、流式 zlib、OpenTelemetry no-op，以及最小 require。
- Middleware 也进验收产物：`examples/next-app/middleware.ts` 匹配 `/mw`（smoke 要求响应头 `x-mw` 与 `set-cookie`）、`/mw-redirect`（跟随到 `/about`）与 `/mw-rewrite`（经 Next 内部代理重写到 `/about`）。edge sandbox 会构造自己的 `vm` context；兼容层的 `vm` 用 `with` 作用域对 sandbox 求值并把顶层声明拷回，这是 edge runtime 依赖的 "sandbox 即 global" 契约，不是 V8 的 realm 隔离。它需要的 Node 形状随暴露逐项补齐：`module.createRequire`、`diagnostics_channel`、`perf_hooks`、`util/types`、`util.debuglog`、`buffer.File`、完整的 `stream/web` 构造器集合，以及全局 timer 返回带 `Symbol.toPrimitive` 的 `Timeout` 对象。
- Server Action 也能跑：`/action` 渲染一个绑定内联 server action 的 form，smoke 把隐藏的 action id 以 multipart 发回，并要求 action 的 redirect 最终落在 `/about?n=42`。action 路径会把请求重新 fetch 给自己并调用 `Response.formData()`：fetch polyfill 现在解析 multipart 与 urlencoded body；`Readable.toWeb` 适配器只结算一次 controller（end 之后再 pull 会二次 close，web controller 会拒绝）。
- 全部 smoke 路由与 Node 基准一致（2026-12-18）。`/boom` 错误页只归一化一个字段：Next 的错误 digest 是 `stringHash(err.message + err.stack)`（`create-error-handler`），而 stack 是引擎输出（QuickJS 与 V8 的栈帧、函数名、行列号都不同），跨引擎不可能相同；页面其余内容逐字节比较。此前的页面差异是真实 bug：head 插入 transform 把内容放在最前面，因为兼容层的 `Buffer` 没有 `indexOf`，Next 的 `indexOfUint8Array` 找不到 `</head>`（现在 `Buffer#indexOf`、`#lastIndexOf`、`#includes` 按 Node 的参数形态实现，由 `builtin-parity` 覆盖）。

## 相关

- `examples/node-compat/`：兼容层的种子实现。
- `examples/next-app/`：真实 Next 工程与本文档的最小修改。
