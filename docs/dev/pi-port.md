---
title: Porting pi to qzjs
description: Running the pi coding agent (badlogic/pi-mono, @mariozechner/pi 0.73.1) on qzjs through the Node compat layer, and what the AOT line can do with it.
---

# Porting pi to qzjs

pi = `badlogic/pi-mono`, the `@mariozechner/pi-*` TypeScript agent. This page records the dependency
assessment, the minimal port, the AOT attempt and the capabilities qzjs still needs. The runnable
port is `examples/pi-port/` (driver, entries and the Intl shim).

Version tested: pi **0.73.1** (installed under `/home/gem/.omp/plugins/node_modules/@mariozechner`).
The packages are ESM, so the port bundles them with esbuild into the compat layer's IIFE entry.

## Dependency matrix

Node builtins imported by the pi packages themselves:

| Builtin | Used by | qzjs layer |
|---|---|---|
| `fs`, `fs/promises`, `path`, `os`, `url`, `module`, `crypto`, `events`, `stream`, `stream/promises`, `perf_hooks`, `string_decoder` | all packages | present |
| `child_process` | pi-coding-agent (bash tool, package manager) | shape throws |
| `readline` | pi-coding-agent, pi-tui (terminal input) | **was missing, added** |
| `http`, `https`, `net`, `tls` | provider SDKs / undici | present (shapes over `serve`/fetch) |

Transitive npm dependencies (bundled): provider SDKs `openai`, `@anthropic-ai/sdk`, `@google/genai`,
`@mistralai/mistralai`, `@aws-sdk/client-bedrock-runtime`, `proxy-agent`, `undici` 7; formatting/UI
`chalk`, `marked`, `cli-highlight`, `get-east-asian-width`, `mime-types`; utilities `typebox`, `diff`,
`glob`, `minimatch`, `ignore`, `yaml`, `uuid`, `strip-ansi`, `proper-lockfile`, `hosted-git-info`,
`jiti`, `file-type`, `extract-zip`, `partial-json`.

Native / platform modules (externalized by the port):

| Module | Role | Status |
|---|---|---|
| `@mariozechner/clipboard` (+ `-linux-x64-gnu`) | clipboard, optional | external, only loaded when used |
| `@silvia-odwyer/photon-node` | image processing (wasm/native) | external |
| `koffi` | FFI, optional in pi-tui | external |

## What runs

`examples/pi-port/run.mjs` bundles an entry with the compat layer and runs it on qzjs:

| Command | Result |
|---|---|
| `run.mjs cli --version` | `0.73.1` |
| `run.mjs cli --help` | full help text (commands, options, tools) |
| `run.mjs cli list` | `No packages installed.` |
| `run.mjs cli -p ... "say hi"` | **blocked on a provider**: a TypeScript extension now loads through jiti (gaps 4-5 fixed), but the CLI stops at `No API key found for the selected model` |
| `run.mjs agent` | one real agent turn on pi's **faux provider**: `EVENTS agent_start,turn_start,message_start,message_end,message_start,message_update,message_update,message_update,message_end,turn_end,agent_end`, `MESSAGES 2`, `LAST [{"type":"text","text":"hello from pi"}]` |

The agent run is pi-agent-core's real loop over pi-ai's registered faux provider - no network and no
TUI, but the same turn/message machinery the coding agent uses.

## Gaps found

Fixed in the compat layer (`examples/node-compat/index.ts`):

1. **`readline` / `readline/promises` missing**. Added line splitting over an input stream and the
   terminal helpers as no-ops on a non-TTY.
2. **`diagnostics_channel.tracingChannel` missing**. lru-cache calls it at load time; added the
   channel bundle and no-op `trace*` helpers.
3. **`process.stdin` missing**. pi reads `process.stdin.isTTY` and its non-interactive path awaits stdin's `end`; the layer now provides an EventEmitter with `isTTY = false` that emits `end` once on `resume()` (selftest covers it).
4. **`module.Module` instance shape**. jiti constructs `new Module(id)` and evaluates an
   extension with `module.exports` as the CommonJS `exports`. The layer's `Module` was a bare
   function, so `exports` was undefined and the first `Object.defineProperty(exports, ...)` in
   every transpiled extension threw `not an object`. The constructor now initializes the
   fields Node 24 sets (`id`, `path`, `exports`, `filename`, `loaded`, `children`); parity
   compares them.
5. **package.json `exports`**. The require resolver only read `main`, so an exports-only
   package (`typebox`, a pi dependency) stayed unresolved and jiti turned the bare
   specifier into `/typebox`. The resolver now honors the `"."` subpath map with the
   `require` / `node` / `default` conditions before falling back to `main` / `index`
   (selftest covers the condition choice).

Shimmed by the port:

6. **`Intl` is absent in qzjs**. pi only uses `Intl.Segmenter` (pi-tui width); `intl-shim.js`
   approximates grapheme segmentation and provides formatter shapes.

Open gaps (not fixed):

7. **`process.exit()` cannot exit**. The layer's implementation throws; pi calls it after printing
   `--version`. The output still appears, but the runtime does not terminate on demand.
8. **`child_process` and `worker_threads.Worker` throw** in the layer; pi's bash tool and any worker
   use cannot run.
9. **No TTY**: pi-tui can render text, but interactive input needs a real terminal and
   `readline` raw mode.
10. **Native addons** (`clipboard`, `photon-node`, `koffi`) cannot load; the port externalizes them
    and pi's optional paths degrade.

## AOT result

`qzc` accepts the port bundle (`--wasm`), so the pi agent entry really goes through the AOT compiler:

- Input: the 6.3 MB bundled agent entry.
- Output: `agent.js` (24 KB loader) + `agent.wasm` (**60.3 MB**), compile ~1.5-2.5 min.
- Running the loader on qzjs: exits 0 with **no output** - the agent's async pipeline never progresses.

Minimal probes pin the cause to the AOT runtime, not to pi:

| Probe | Result |
|---|---|
| `console.log("AOT hello", 1 + 2)` | prints |
| `var x = Promise.resolve(1)` | resolves (`[object Promise]`) |
| `new Promise(res => res(1)).then(v => console.log(v))` | executor runs synchronously, `then` callback runs on the microtask queue |
| `setTimeout(fn, 0)` | arms a host timer; the callback fires from the tick loop (in-module) or the JS event loop |
| `async function f(){ await Promise.resolve(); console.log("done") }` | prints `done` |
| `async function f(){ await new Promise(r => setTimeout(r, 0)); console.log("done") }` | prints `done` (timer globals exist for interp code) |

Promise construction, timers and the await continuation now work in minimal programs: closure
arguments are materialized as JS functions, the host owns a timer table driven by `qz_tick`
(in-module) or the native event loop (JS host), and interp code sees the timer globals. The AOT run
of the pi entry still prints nothing, and the failure is now isolated: evaluating the interp copy
throws `TypeError: cannot read property 'fs' of undefined` because the bundled code reads
`globalThis.qzjs.fs`. That global belongs to the qzjs polyfill, which by the layering rule is
provided only by the host JS engine outside wasm; qzvm (the engine inside wasm) does not provide
it. The pi entry therefore depends on the polyfill from inside the guest, which the boundary does
not allow us to "fix" by running the polyfill there. Whether AOT should delegate interp code to
the host engine, or reject modules that need the polyfill, is a design decision.

## Capabilities qzjs needs

Ordered by what blocks pi the most:

1. **`Intl`** at least `Segmenter` (TUI width); a fuller `Intl` helps provider SDKs.
2. **`process.exit()`** with real process semantics.
3. **`child_process`** (or a host-provided tool bridge) for the bash tool.
4. **`worker_threads`** for extensions that parallelize.
5. **A TTY / raw-mode readline** for the interactive TUI.
6. **Native addon alternatives**: clipboard (optional), image processing, FFI.
7. **Address-family fallback** in the HTTP client (dual-stack `localhost`).
8. **A design decision for interp code that needs the qzjs polyfill** (e.g. `globalThis.qzjs.fs`): the polyfill lives only in the host engine outside wasm, so the guest cannot run it. Delegate interp to the host engine or reject such modules.

## Reproduction

```sh
make build                       # or use a real-I/O build: QZJS=build-modes/qzjs
node examples/pi-port/run.mjs cli --version
node examples/pi-port/run.mjs cli --help
node examples/pi-port/run.mjs agent
node examples/pi-port/run.mjs aot  # ~2.5 min: qzc --wasm, then run the loader
```

`PI_ROOT` defaults to `/home/gem/.omp/plugins/node_modules`; set it to another install if needed.
