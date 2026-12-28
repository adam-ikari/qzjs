# node-compat

Node.js API compatibility layer for qzjs, implemented on qzjs's public JS API
(WinterTC globals plus `qzjs.*`), with no native addons.

Boundaries: this is a separate consumer, not qzjs kernel code; it is not part
of the WinterTC polyfill bundle, `src/qzvm`, the `libqzvm*.wasm` guests, or an
AOT target. It uses only qzjs's public JS API; internal objects such as
`__native__` are not read.

Process system: `process`, `os`, `child_process` and resource counters are a
pure-JS virtual system over a deterministic process table. No host shell or
real process is invoked; unknown commands follow shell-like status 127.
`process.kill` operates on the virtual process table only.

Everything is guarded (`if (!g.process)`): when the host already provides an
API, the host's wins.

- `process` / `Buffer` / `EventEmitter` / `global`
- `path` / `url` / `querystring` / `util` / `assert` / `os` / `events` / `fs`
  (sync, callback and promises), `stream` (readable-stream), `zlib`, `timers`
  (Node `Timeout` objects), `crypto` (sync hashes, HMAC, MD5), `string_decoder`
- `http` / `https` / `net` / `tls` / `dns` / `vm` / `module` / `worker_threads`
  shapes, `diagnostics_channel`, `perf_hooks`, `http2` shape,
  `AsyncLocalStorage` on `qzjs.asyncContext`
- `require`: builtins plus file/package loading over `qzjs.fs` (the
  `node_modules` walk, `package.json` main, directory index, absolute JSON and
  JS chunks through `qzjs.evalScript`); `require.resolve` and
  `require.extensions` are patchable like Node's

Import it for side effects (`import "../node-compat/index";`) before the code
that expects Node globals. Used by the Next standalone acceptance artifact.

## Regression scripts

- `next-standalone-smoke.mjs`: bundles the server artifact of
  `examples/next-app/.next/standalone` together with the compat layer using
  esbuild, starts it on qzjs, and exercises every route: pages (`/`, `/about`,
  `/meta`, `/counter`, `/search?q=hi`), dynamic params and request-scoped APIs
  (`/greet/qz`, `/inspect`), streaming (`/stream`, `/api/stream`), middleware
  (`/mw`, `/mw-redirect`, `/mw-rewrite`), error pages (`/nope`, `/notfound`,
  `/boom`), redirect (`/redirect`), a POST echo, a 1 MiB binary body, a
  server-action form post and the first `/_next/static` chunk. With
  `SMOKE_ORACLE=1` it also runs the untouched standalone entry on Node and
  requires identical GET bodies; the only normalized field is the `/boom`
  error digest, which Next derives from the engine's stack. First run
  `npm install && npx next build` in `examples/next-app`, and a real-I/O qzjs build
  (`QZJS=build_rt/qzjs`; the mock-libuv default has no `serve()`/TCP).
- `selftest.mjs`: bundles `selftest.cjs` with the compat layer and runs it on
  qzjs (nextTick argument forwarding, Writable finish, PassThrough pipe,
  directory require, Buffer encodings, fs callbacks). Needs no Next build;
  `QZJS=build-modes/qzjs` selects the binary. Registered as ctest
  `node_compat_selftest`.
- `builtin-parity.mjs`: runs `builtin-parity.cjs` on Node (the oracle) and on
  qzjs through the compat layer, then diffs the results line by line (path,
  url, querystring, string_decoder, util, events, assert, buffer, crypto, sync
  and async fs, stream, http shape, AsyncLocalStorage, `formData`, timer
  phases). Needs no Next build. Registered as ctest
  `node_compat_builtin-parity`; the two KNOWN entries are architectural limits
  of the host loop, printed instead of dropped.
- `stack-depth-probe.js`: binary-searches the JS recursion depth (about 1064
  frames with the default 1MB stack), for comparing builds with different
  `QZ_JS_STACK_SIZE`.
