# next-app

Next 脚手架形状的示例源码：app 路由（`layout.tsx` / `page.tsx` / `route.ts`），全部是 TSX/TS 组件。

## 在 Node 里构建

```sh
npm install
npx next build
```

产物在 `.next/`，服务端 chunk 是 webpack 模块，依赖 Next 的服务端运行时（`next/dist/compiled/next-server/app-page.runtime`、async_hooks、streams 等）。

## 与 qzjs 的关系

- 这个工程是**源码参照**：Next 的目录约定与 TSX 组件写法。
- 运行期验证走 `examples/node-compat/`：把 `.next/standalone/server.js` 用 esbuild 预打包，在 qzjs 上运行同一产物。当前 Next standalone server 能在 qzjs 上启动并服务请求，渲染路径仍在逐项补齐（见 `docs/dev/node-compat.md`）。
