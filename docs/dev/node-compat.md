# Node 兼容层

qzjs 本身不兼容 Node，也不会兼容 Node。Node 兼容是 **qzjs + 兼容层** 的效果：兼容层是一个可替换的消费者，运行在 qzjs 之上，不进入 qzjs 内核。

## 契约

- 兼容层只使用 qzjs 的 **JS API**：`globalThis.qzjs`（fs、storage、http2 等）、`navigator`、`fetch` / `serve`、`sqlite`、`Worker`、timer，以及 W3C File System。
- qzjs 不提供公开的 C ABI 给兼容层；C 侧接口属于宿主嵌入与内部实现。
- 兼容层不使用内部头文件。
- 只有 qzjs 的公共 C ABI（`qz_config_t` / `QZ_ABI_VERSION`）有版本承诺；兼容层自己的约定（模块面、事件循环语义）属于兼容层的承诺，与 qzjs 的 ABI 无关。

## 不提供的能力

- **不提供加载 `.so` / `.node` 的 API**。原生 addon 依赖平台与架构，违反 qzjs 跨平台的定位。
- N-API 是 C ABI，在只有 JS API 的公开面上无法实现；它不在兼容层范围内。
- `require("./x.node")` 必须响亮失败（`ERR_DLOPEN_FAILED`），不静默返回空模块。
- V8/NAN addon、inspector、`vm` 的 V8 专属行为、`v8` 堆统计同样不支持，调用即报错。

## 兼容层覆盖范围

纯 JS 的 Node 语义，全部基于 qzjs JS API 实现：

| Node 面 | 实现来源 |
|---|---|
| `fs` / `path` / `url` / `util` / `events` / `stream` | 纯 JS；fs 转调 `navigator.storage` / `qzjs.fs` 的 W3C 面 |
| `http` / `https` / `net` / `dns` | `fetch` / `serve` / `qzjs.http2` / TCP 能力 |
| `crypto` | WebCrypto 与 qzjs 哈希能力 |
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

## 相关

- `examples/node-compat/`：兼容层的种子实现。
- `examples/next-app/`：真实 Next 工程与本文档的最小修改。
- `examples/next-style-site/`：同目录形状的最小 SSR 示例（仅作对照）。
