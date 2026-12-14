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
- 真正能在 qzjs 上跑的是同目录形状的最小实现 `../next-style-site`：同样的 `app/**/page.tsx` + `layout.tsx`，由 Node 的 esbuild 降 JSX，qzc 编译成 wasm，qzjs 通过事件桥按请求派发。
- 直接让 `next build` 的服务端产物在 qzjs guest 里运行还不可行：它需要完整的 Node 运行时与 Next 服务端运行时。
