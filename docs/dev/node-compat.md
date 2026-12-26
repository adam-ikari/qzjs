---
title: Node compatibility layer
description: How the compatibility layer runs a Next project on qzjs using only qzjs's public JS API.
---

# Node compatibility layer

qzjs itself is not Node-compatible, and will not be. Node compatibility is the effect of **qzjs + a compatibility layer**: the layer is a replaceable consumer that runs on top of qzjs and does not enter the qzjs kernel.

## Contract

- The layer uses only qzjs's **JS API**: `globalThis.qzjs` (fs, storage, http2, ...), `navigator`, `fetch` / `serve`, `sqlite`, `Worker`, timers, and the W3C File System.
- qzjs exposes no public C ABI to the layer; the C side belongs to host embedding and internal implementation.
- The layer does not use internal headers.
- Only qzjs's public C ABI (`qz_config_t` / `QZ_ABI_VERSION`) carries a version promise; the layer's own conventions (module surface, event-loop semantics) are the layer's promises, unrelated to qzjs's ABI.

## Boundaries

- **Not part of qzjs**: the layer lives outside the kernel (`src/host`, `src/io`, `src/control`, `src/ext`), outside the WinterTC polyfill bundle (`src/polyfill/src/**`), and outside qzvm (`src/qzvm/**`). It adds no C code; the seed implementation is `examples/node-compat/index.ts`.
- **Not part of wasm/AOT**: it is not compiled into `libqzvm.wasm` or `libqzvm-qzjs.wasm` and is not an AOT target. It runs only where qzjs's public JS API surface exists; an AOT guest without that surface is out of scope.
- **Public JS API only**: it may use WinterTC globals and `globalThis.qzjs` (`fs`, `storage`, `http2`, `evalScript`, `asyncContext`), never internal `__native__`/PAL objects or internal headers. Host facts missing from the public surface must be promoted to public `qzjs` JS API (or degraded in the layer), not read from internals.
- **Known deviation (audit 2026-12-24)**: `examples/node-compat/index.ts` still reads `g.__native__` for `pid`/`ppid`/`execPath`/`kill`/`getuid`/`getgid`/`cwd`, `os.*` host facts (`cpuCount`/`freemem`/`totalmem`/`uptime`/`machine`/`version`), `memoryUsage`/`cpuUsage`/`resourceUsage`, `writeStdout`/`writeStderr`, and `execSync`. This violates the boundary above and will be removed once those capabilities are exposed on the public `qzjs` JS API.

## Compatibility scope

Only Node's **JS API surface** is compatible; full Node compatibility is not promised. The criterion is the built-in modules and behavior visible to JS in Node's documentation: module exports, arguments, return values, error codes, event ordering.

Not promised: V8 internals and `v8` heap-statistics details, C++ bindings and `process.binding`, the process/thread model, performance characteristics, undocumented behavior. Compatibility is scored per module, and conclusions come from regressing the same artifact on qzjs, never from an overall claim of "Node-compatible".

## Not provided

- **No API for loading `.so` / `.node`**. Native addons depend on platform and architecture, which violates qzjs's cross-platform positioning.
- N-API is a C ABI and cannot be implemented on a public surface that only has a JS API; it is out of the layer's scope.
- `require("./x.node")` must fail loudly (`ERR_DLOPEN_FAILED`), not silently return an empty module.
- V8/NAN addons, inspector, `vm`'s V8-specific behavior, and `v8` heap statistics are likewise unsupported and throw when called.

## Compat layer coverage

Pure-JS Node semantics, all implemented on the qzjs JS API:

| Node surface | Implementation source |
|---|---|
| `fs` / `path` / `url` / `util` / `events` / `stream` | Pure JS; fs is built on `qzjs.fs`: the async surface forwards to the W3C File System, the sync surface uses qzjs's sync primitives |
| `http` / `https` / `net` / `dns` | `fetch` / `serve` / `qzjs.http2` / TCP capabilities |
| `crypto` | WebCrypto and qzjs hash capabilities |
| `zlib` (streaming) | `CompressionStream` / `DecompressionStream` (gzip, deflate, deflate-raw); the synchronous and one-shot entries throw, since the host API is async |
| `sqlite` | the `sqlite` global |
| `worker_threads` | `Worker` + MessagePort |
| `timers` / `setImmediate` / `process.nextTick` | the layer's event queue and microtask semantics |
| `AsyncLocalStorage` / `async_hooks` | the layer's context stack |
| `require` / ESM loader / `node_modules` resolution | a runtime module system over `qzjs.fs` |
| `process` / `Buffer` / `global` | filled in by pure JS |

## Real target: a Next project

The acceptance target is `examples/next-app` in this repository (a real Next scaffold project).

Only minimal changes to the Next project:

```js
// next.config.mjs
output: "standalone",              // pure-JS standalone server entry
images: { unoptimized: true },      // no sharp (native module) at runtime
```

- `next build` runs in Node (the build uses `@next/swc`).
- qzjs handles the runtime: `.next/standalone/server.js` is pure JS and the artifact contains no `.node` file.
- All further adaptation happens inside the compatibility layer; Next project sources are not modified again.

## Method

1. Pre-bundle `.next/standalone/server.js` with esbuild, `--external:node:*`, to get the full static dependency list.
2. Run the same artifact on qzjs; the first failure is the next capability to implement.
3. After each module is filled in, regress with the same Next artifact.
4. Score compatibility per module; "it seems to run" is not a conclusion.

Known direct server-entry dependencies (sampled from the Next 16.5.1 standalone artifact):

```
crypto, node:stream, node:zlib, path, util
```

At runtime more built-ins are dynamically required (`http`, `fs`, `events`, `buffer`, `process`, etc.), so the bundling result is the authoritative list.

## Synchronous fs

Node's module loading, config reading, and a lot of server code need synchronous file access at the call site (`readFileSync`, `existsSync`, `openSync`, ...). The W3C File System only has async handles, and obtaining a sync access handle is itself async: the layer cannot manufacture sync semantics from async APIs.

So qzjs exposes a set of sync primitives (the sync surface of `qzjs.fs`), with the C layer providing only capabilities:

- Path level: `statSync` / `lstatSync` / `mkdirSync` / `readdirSync` / `unlinkSync` / `rmdirSync` / `renameSync` / `realpathSync` / `readlinkSync` / `symlinkSync` / `linkSync` / `chmodSync` / `utimesSync` / `fchmodSync` / `futimesSync` / `accessSync` / `existsSync`
- Content level: `readFileSync` / `readFileBinarySync` / `writeFileSync`
- fd level: `openSync` (flags string or number, mode) / `closeSync` / `readSync` / `writeSync` / `preadSync` / `pwriteSync` / `ftruncateSync` / `fsyncSync` / `fstatSync` / `sizeSync`

Node's argument shapes, defaults, and error codes are implemented by the layer; qzjs does not provide Node semantics.

## JS stack depth

QuickJS's JS stack budget is `JS_DEFAULT_STACK_SIZE` (1MB), deducted on every JS call. Ordinary recursion throws `RangeError: Maximum call stack size exceeded` at about 1064 frames, while Node reaches about 12288 on the same machine. The minimal reproduction and measurement is `examples/node-compat/stack-depth-probe.js` (binary-searches the maximum depth):

```sh
build/qzjs examples/node-compat/stack-depth-probe.js   # r(1200): RangeError / max depth 1064
node      examples/node-compat/stack-depth-probe.js   # r(1200): ok        / max depth 12288
```

qzjs's JS thread is created by libuv, and the thread stack defaults to `RLIMIT_STACK` (8MB on this machine), so the 1MB budget uses only 1/8 of the thread stack. For deeper recursion (Next's render pipeline), configure `-DQZ_JS_STACK_SIZE=<bytes>` (a CMake option; the Release default is unchanged):

```sh
cmake -S . -B build -DQZ_JS_STACK_SIZE=4194304 && ninja -C build qzjs
build/qzjs examples/node-compat/stack-depth-probe.js   # r(1200): ok / max depth 4341
```

Cost: the budget is only the engine's check limit and **does not reserve memory**. The thread stack was already reserved per `RLIMIT_STACK` before the budget was raised, so an idle thread's RSS is unchanged; only threads that actually recurse deeper commit more stack pages (at worst about 3MB more RSS for 4MB vs 1MB). The premise is that the budget must stay clearly below the thread stack (native frames share the same stack): do not raise it when `RLIMIT_STACK` is small (or musl's 2MB fallback), or first specify the thread stack explicitly with `uv_thread_create_ex(UV_THREAD_HAS_STACK_SIZE)`. Sanitizer builds already pin 4MB in `qz_runtime_init`.

## Current status (2026-12-18)

- `examples/next-app` builds `.next/standalone` with Next 16.5.1.
- Repeatable regression entry point: `QZJS=build_rt/qzjs node examples/node-compat/next-standalone-smoke.mjs` (needs a real-I/O build: `serve()`/TCP are absent from the mock-libuv one) (esbuild bundle + start on qzjs; it passes once `/`, `/about`, `/api/hello`, the dynamic `/greet/qz` (params promise), the streaming `/stream` (Suspense), `/inspect` (request-scoped `cookies()` / `headers()`), `/search?q=hi` (the searchParams promise), `/redirect` (a server redirect followed to `/about`), `/meta` (`generateMetadata`), `/counter` (a client component rendered on the server), the streaming route handler `/api/stream` and `/mw` (middleware, checked by its `x-mw` response header) and `/isr` (incremental cache, checked by `x-nextjs-cache: HIT`) all answer 200 with the expected text, `/nope` and `/notfound` (notFound from a page) answer 404 and `/boom` answers 500 with the error page, five concurrent `/greet/qz` renders agree in size, a POST to `/api/echo` returns the JSON body it received, a server-action form post ends at `/about?n=42`, `/api/big` returns a 1 MiB binary body intact, and the first `/_next/static` chunk referenced by `/` also answers 200; on failure it prints the first error and diagnostics). `SMOKE_ROUTES` overrides the checked routes; `SMOKE_ORACLE=1` also runs the standalone entry on Node and requires identical GET bodies (the engine-derived error digest is normalized, see below). It syncs `.next/static` next to `server.js`, as a deployment does.
- Layer-only regression: `node examples/node-compat/selftest.mjs` bundles `selftest.cjs` with the layer and runs it on qzjs (nextTick argument forwarding, Writable finish, PassThrough pipe, directory require, Buffer encodings, fs callbacks). It needs no Next build and also works on a mock-libuv qzjs.
- Node-parity regression: `node examples/node-compat/builtin-parity.mjs` runs the same cases on Node and on qzjs and diffs them (path, url, querystring, string_decoder, util, events, assert, buffer, os, crypto hashes, sync fs). Both this and the layer self-test are registered as ctest targets (`node_compat_builtin-parity`, `node_compat_selftest`) when Node is found; without esbuild they exit 77, which ctest reports as skipped. The same drivers run against a real-I/O ISOLATED build with
  `QZJS=build_rt/qzjs` (204 parity cases match Node, 2 known differences; the self-test prints
  `node-compat-selftest: OK`).
- Compat layer and Next load order are now fixed: `require` is installed first in the layer, and readable-stream is loaded lazily at the stream section (it requires buffer/events/string_decoder/process/stream at load time).
- The standalone server starts on qzjs: `/`, `/about` (prerendered pages) and `/api/hello` (dynamic route handler) all return 200. Remaining gaps are addressed by continuing to regress the same artifact.
- The layer covers: Buffer (hex/base64/latin1), path, url, util, assert, string_decoder, os, timers, module, process events and stream fields, the sync and async fs surfaces, stream, http/https, net/tls/vm/v8/inspector/tty/dns/querystring/async_hooks shapes, streaming zlib, OpenTelemetry no-op, and a minimal require.
- Middleware is part of the artifact: `examples/next-app/middleware.ts` matches `/mw` (the smoke requires the `x-mw` and `set-cookie` response headers), `/mw-redirect` (followed to `/about`) and `/mw-rewrite` (rewritten to `/about` through Next's internal proxy). The edge sandbox constructs its own `vm` context; the layer's `vm` evaluates against the sandbox with a `with` scope and copies top-level declarations back, which is the sandbox-as-global contract the edge runtime uses, not V8 realm isolation. The Node shapes it needed were filled in as they surfaced: `module.createRequire`, `diagnostics_channel`, `perf_hooks`, `util/types`, `util.debuglog`, `buffer.File`, the full `stream/web` set and `Timeout` objects from the global timers.
- Server Actions run too: `/action` renders a form bound to an inline server action, and the smoke posts the hidden action id back as multipart and requires the action's redirect to end at `/about?n=42`. The action path re-fetches the request to itself and calls `Response.formData()`: the fetch polyfill now parses multipart and urlencoded bodies, and the `Readable.toWeb` adapter settles its controller once (a pull after end closed it a second time, which the web controller rejects).
- Every smoke route is identical to the Node oracle (2026-12-18). The `/boom` error page is compared with one field normalized: Next computes the error digest as `stringHash(err.message + err.stack)` (`create-error-handler`), and a stack is engine output (QuickJS vs V8 frames, names, line/column numbering), so the digest can never match across engines. Everything else on the page is compared exactly. Earlier page differences were real bugs: the head-insertion transform prepended its payload because the layer's `Buffer` had no `indexOf`, so Next's `indexOfUint8Array` never found `</head>` (`Buffer#indexOf`, `#lastIndexOf` and `#includes` now follow Node's argument shapes, covered by `builtin-parity`).

## Related

- `examples/node-compat/`: seed implementation of the compat layer.
- `examples/next-app/`: the real Next project and the minimal changes described here.
