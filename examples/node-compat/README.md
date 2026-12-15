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
