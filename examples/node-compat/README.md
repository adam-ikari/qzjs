# node-compat

Node.js API polyfill for qzjs, implemented on WinterTC globals (and pure JS
where the qzc wasm guest has nothing):

- `process` - `env` (from `globalThis.env`), `platform`, `version`, `cwd`,
  `argv`, `nextTick`, `exit`
- `TextEncoder` / `TextDecoder` - pure-JS UTF-8 when the host lacks them
- `Buffer` - `from` / `alloc` / `concat` / `toString` on `Uint8Array`
- `path` - `join` / `normalize` / `basename` / `extname` / `dirname` / `sep`
- `EventEmitter` - `on` / `once` / `off` / `emit`
- `os` - `platform` / `tmpdir` / `EOL`, `crypto.randomUUID`

Import it for side effects (`import "../node-compat/index";`) before the code
that expects Node globals. Everything is guarded (`if (!g.process)`), so on a
host that already provides an API the native one wins.

Used by the Next standalone experiment: import it before the server bundle.

## 回归脚本

- `next-standalone-smoke.mjs`：把 `examples/next-app/.next/standalone` 的服务端产物与兼容层一起用 esbuild 打包，在 qzjs 上启动；看到 Next `Ready` 即通过，失败时打印第一处错误和诊断。先在 `examples/next-app` 里 `npm install && npx next build`，并 `make build`。
- `stack-depth-probe.js`：二分测量 JS 递归深度（默认 1MB 栈约 1064 层），用于比较不同 `QZ_JS_STACK_SIZE` 构建。
