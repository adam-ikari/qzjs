# node-compat

Node.js API polyfill for qzjs, implemented on WinterTC globals (and pure JS
where the qzc wasm guest has nothing):

- `process` - `env` (from `globalThis.env`), `platform`, `version`, `cwd`,
  `argv`, `nextTick`, `exit`
- `TextEncoder` / `TextDecoder` - pure-JS UTF-8 when the host lacks them
- `Buffer` - `from` / `alloc` / `concat` / `toString` / `indexOf` / `lastIndexOf` / `includes` on `Uint8Array`
- `path` - `join` / `normalize` / `basename` / `extname` / `dirname` / `sep`
- `EventEmitter` - `on` / `once` / `off` / `emit`
- `os` - `platform` / `tmpdir` / `EOL`, `crypto.randomUUID`

Import it for side effects (`import "../node-compat/index";`) before the code
that expects Node globals. Everything is guarded (`if (!g.process)`), so on a
host that already provides an API the native one wins.

Used by the Next standalone experiment: import it before the server bundle.

## Regression scripts

- `next-standalone-smoke.mjs`: bundles the server artifact of `examples/next-app/.next/standalone` together with the compat layer using esbuild, then starts it on qzjs; it passes once `/`, `/about`, `/api/hello`, `/greet/qz`, `/stream` and the first `/_next/static` chunk referenced by `/` all answer 200 (with the expected page text), and on failure it prints the first error and diagnostics. With `SMOKE_ORACLE=1` it also runs the untouched standalone entry on Node and requires every GET body to be byte-identical (except the known `/boom` error-page difference). First run `npm install && npx next build` in `examples/next-app`, and `make build`.
- `selftest.mjs`: bundles `selftest.cjs` with the compat layer and runs it on qzjs (nextTick argument forwarding, Writable finish, PassThrough pipe, directory require, Buffer encodings, fs callbacks). Needs no Next build; `QZJS=build-modes/qzjs` selects the binary.
- `builtin-parity.mjs`: runs `builtin-parity.cjs` on Node (the oracle) and on qzjs through the compat layer, then diffs the results line by line (path, url, querystring, string_decoder, util, events, assert, buffer). Needs no Next build.
- `stack-depth-probe.js`: binary-searches the JS recursion depth (about 1064 frames with the default 1MB stack), for comparing builds with different `QZ_JS_STACK_SIZE`.
